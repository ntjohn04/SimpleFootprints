#include "Footprints.h"

#include <chrono>
#include <cstring>
#include <thread>

// How a footprint gets placed:
//   1. The engine fires BGSFootstepEvent (on an animation worker thread) when a foot plants.
//   2. We queue a main-thread task that calls BGSImpactManager::PlayImpactEffect from that foot bone, straight down.
//   3. The engine raycasts, reads the ground material itself and, if our in-memory impact data set maps that material,
//      places our impact's decal. Hard ground (stone, wood, ...) simply isn't in the set, so nothing is placed.
// Nothing is saved: the forms are created in memory at startup and decals are temporary effects.
namespace Footprints
{
	namespace
	{
		enum Foot : std::uint8_t
		{
			kLeft,
			kRight
		};

		// Relative to Data\Textures\, the same form vanilla texture sets store their paths in.
		constexpr auto kDiffuse = "SimpleFootprints\\placeholder.dds";
		constexpr auto kNormal = "SimpleFootprints\\placeholder_n.dds";

		constexpr const char* kFootNodeNames[2]{ "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" };
		constexpr float       kPickLength = 96.0f;  // game units below the foot bone to search for ground

		RE::BGSTextureSet* g_textureSet = nullptr;
		RE::BGSTextureSet* g_vanillaSet = nullptr;  // a vanilla decal texture set, for ID calibration

		RE::BGSImpactData*    g_impact = nullptr;             // our placeholder decal
		RE::BGSImpactData*    g_vanillaImpact = nullptr;      // a vanilla decal impact, for debugging
		RE::BGSImpactDataSet* g_impactSet = nullptr;          // enabled soft materials -> g_impact
		RE::BGSImpactDataSet* g_vanillaImpactSet = nullptr;   // enabled soft materials -> g_vanillaImpact
		RE::BGSImpactDataSet* g_testSet = nullptr;            // every material -> g_impact ("test print")
		RE::BGSImpactDataSet* g_vanillaTestSet = nullptr;     // every material -> g_vanillaImpact

		std::thread::id g_mainThread;

		std::atomic<std::uint32_t>         g_steps{ 0 };
		std::atomic<std::uint32_t>         g_placed{ 0 };
		std::atomic<std::uint32_t>         g_skipped{ 0 };
		std::atomic<RE::MATERIAL_ID>       g_lastMaterial{ RE::MATERIAL_ID::kNone };
		std::array<std::atomic<double>, 2> g_lastStepTime{};  // seconds, steady clock

		template <class T>
		T* CreateForm()
		{
			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<T>();
			return factory ? factory->Create() : nullptr;
		}

		double NowSeconds()
		{
			using namespace std::chrono;
			return duration<double>(steady_clock::now().time_since_epoch()).count();
		}

		bool ContainsNoCase(std::string_view a_text, std::string_view a_word)
		{
			return std::search(a_text.begin(), a_text.end(), a_word.begin(), a_word.end(), [](char a, char b) {
				return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
			}) != a_text.end();
		}

		std::optional<Foot> FootFromTag(std::string_view a_tag)
		{
			if (ContainsNoCase(a_tag, "left")) {
				return kLeft;
			}
			if (ContainsNoCase(a_tag, "right")) {
				return kRight;
			}
			return std::nullopt;
		}

		// Diagnostic only: landscape material under the foot (safe; exteriors only).
		RE::MATERIAL_ID LandMaterialUnder(RE::Actor* a_actor, Foot a_foot)
		{
			const auto cell = a_actor->GetParentCell();
			const auto tes = RE::TES::GetSingleton();
			if (!cell || cell->IsInteriorCell() || !tes) {
				return RE::MATERIAL_ID::kNone;
			}
			RE::NiPoint3 pos = a_actor->GetPosition();
			if (const auto root = a_actor->Get3D(false)) {
				if (const auto node = root->GetObjectByName(kFootNodeNames[a_foot])) {
					pos = node->world.translate;
				}
			}
			return tes->GetLandMaterialType(pos);
		}

		void HandleStep(Foot a_foot, bool a_test)
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			if (!player || !player->GetParentCell() || !player->Get3D(false) || !impacts) {
				return;
			}

			const bool vanilla = Settings::debugVanillaTexture;
			const auto set = a_test ? (vanilla ? g_vanillaTestSet : g_testSet) : (vanilla ? g_vanillaImpactSet : g_impactSet);
			if (!set) {
				return;
			}
			if (g_impact) {
				auto& d = g_impact->dData.data;
				d.decalMinWidth = d.decalMaxWidth = d.decalMinHeight = d.decalMaxHeight = Settings::size;
			}

			const int    rotation = Settings::debugRotationMode;
			RE::NiPoint3 down{ 0.0f, 0.0f, -1.0f };
			const bool   played = impacts->PlayImpactEffect(player, set, kFootNodeNames[a_foot], down, kPickLength,
				  rotation == 1, rotation == 2);
			played ? ++g_placed : ++g_skipped;

			const auto land = LandMaterialUnder(player, a_foot);
			g_lastMaterial = land;
			logger::debug("  [{}] {}: land material {} -> PlayImpactEffect {} (rotation mode {}){}", a_foot == kLeft ? "L" : "R",
				a_test ? "test print" : (vanilla ? "vanilla impact" : "footprint"), RE::MaterialIDToString(land),
				played ? "true" : "false", rotation, std::this_thread::get_id() == g_mainThread ? "" : "  [NOT MAIN THREAD]");
		}

		class FootstepSink final : public RE::BSTEventSink<RE::BGSFootstepEvent>
		{
		public:
			static FootstepSink* GetSingleton()
			{
				static FootstepSink sink;
				return &sink;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::BGSFootstepEvent* a_event, RE::BSTEventSource<RE::BGSFootstepEvent>*) override
			{
				if (!a_event || !Settings::enabled) {
					return RE::BSEventNotifyControl::kContinue;
				}
				const auto actor = a_event->actor.get();
				if (!actor || !actor->IsPlayerRef()) {
					return RE::BSEventNotifyControl::kContinue;
				}

				++g_steps;
				const std::string_view tag = a_event->tag.c_str();
				const auto             foot = FootFromTag(tag);
				if (!foot) {
					logger::debug("Step '{}' (no foot, ignored)", tag);
					return RE::BSEventNotifyControl::kContinue;
				}

				const double now = NowSeconds();
				auto&        last = g_lastStepTime[*foot];
				if (now - last.load() < Settings::minStepInterval) {
					logger::debug("Step '{}' throttled", tag);
					return RE::BSEventNotifyControl::kContinue;
				}
				last = now;

				logger::debug("Step '{}'", tag);
				// Footstep events arrive on animation worker threads; the impact is played on the main thread.
				SKSE::GetTaskInterface()->AddUITask([f = *foot] { HandleStep(f, false); });
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// ---- startup: texture set ------------------------------------------------------------------------------

		bool SameID(const RE::BSResource::ID& a, const RE::BSResource::ID& b)
		{
			return a.file == b.file && a.dir == b.dir && std::memcmp(a.ext, b.ext, sizeof(a.ext)) == 0;
		}

		RE::BGSTextureSet* FindVanillaDecalSet()
		{
			const auto dh = RE::TESDataHandler::GetSingleton();
			if (!dh) {
				return nullptr;
			}
			for (const auto set : dh->GetFormArray<RE::BGSTextureSet>()) {
				if (set && set->decalData) {
					const auto path = set->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
					if (path && *path) {
						return set;
					}
				}
			}
			return nullptr;
		}

		// Works out how the engine hashes texture paths into textureFileIDs by matching a vanilla set's stored ID.
		std::optional<std::string> CalibratePathPrefix(RE::BGSTextureSet* a_vanilla)
		{
			const auto  path = a_vanilla->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
			const auto& stored = a_vanilla->textureFileIDs[RE::BSTextureSet::Texture::kDiffuse];
			for (const auto prefix : { "", "textures\\", "Textures\\", "data\\textures\\" }) {
				RE::BSResource::ID id{};
				id.GenerateFromPath((std::string(prefix) + path).c_str());
				if (SameID(id, stored)) {
					logger::info("Texture ID scheme: prefix '{}' (from vanilla {:08X})", prefix, a_vanilla->GetFormID());
					return std::string(prefix);
				}
			}
			logger::warn("No texture path prefix reproduces the vanilla ID; leaving our IDs as the engine set them");
			return std::nullopt;
		}

		bool CreateTextureSet()
		{
			using Tex = RE::BSTextureSet::Texture;

			g_textureSet = CreateForm<RE::BGSTextureSet>();
			if (!g_textureSet) {
				logger::error("Could not create the footprint texture set");
				return false;
			}
			g_textureSet->SetTexturePath(Tex::kDiffuse, kDiffuse);
			g_textureSet->SetTexturePath(Tex::kNormal, kNormal);

			g_vanillaSet = FindVanillaDecalSet();
			if (g_vanillaSet) {
				if (const auto prefix = CalibratePathPrefix(g_vanillaSet)) {
					g_textureSet->textureFileIDs[Tex::kDiffuse].GenerateFromPath((*prefix + kDiffuse).c_str());
					g_textureSet->textureFileIDs[Tex::kNormal].GenerateFromPath((*prefix + kNormal).c_str());
				}
			}
			logger::info("Footprint texture set ready: diffuse '{}'", g_textureSet->GetTexturePath(Tex::kDiffuse));
			return true;
		}

		// ---- startup: impact forms -----------------------------------------------------------------------------

		RE::BGSImpactData* FindVanillaDecalImpact()
		{
			const auto dh = RE::TESDataHandler::GetSingleton();
			if (!dh) {
				return nullptr;
			}
			for (const auto impact : dh->GetFormArray<RE::BGSImpactData>()) {
				if (impact && impact->decalTextureSet &&
					!impact->data.flags.any(RE::BGSImpactData::IMPACT_DATA_DATA::Flag::kNoDecalData)) {
					return impact;
				}
			}
			return nullptr;
		}

		// Maps every enabled soft surface's material(s) to a_impact.
		void FillSoftSet(RE::BGSImpactDataSet* a_set, RE::BGSImpactData* a_impact)
		{
			if (!a_set || !a_impact) {
				return;
			}
			a_set->impactMap.clear();
			const auto dh = RE::TESDataHandler::GetSingleton();
			for (const auto type : dh->GetFormArray<RE::BGSMaterialType>()) {
				if (!type) {
					continue;
				}
				const auto surface = Classify(type->materialID);
				if (surface && Settings::IsOn(*surface)) {
					a_set->impactMap.insert_or_assign(type, a_impact);
				}
			}
		}

		// Maps every material to a_impact.
		void FillAllSet(RE::BGSImpactDataSet* a_set, RE::BGSImpactData* a_impact)
		{
			if (!a_set || !a_impact) {
				return;
			}
			for (const auto type : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSMaterialType>()) {
				if (type) {
					a_set->impactMap.insert_or_assign(type, a_impact);
				}
			}
		}

		bool CreateImpacts()
		{
			g_vanillaImpact = FindVanillaDecalImpact();
			if (!g_vanillaImpact) {
				logger::error("No vanilla decal impact found to base footprints on");
				return false;
			}
			logger::info("Vanilla decal impact for debugging: {:08X} '{}'", g_vanillaImpact->GetFormID(), g_vanillaImpact->model.c_str());

			g_impact = CreateForm<RE::BGSImpactData>();
			if (!g_impact) {
				logger::error("Could not create the footprint impact");
				return false;
			}
			// Vanilla placement settings; no model, sound or hazard, just our decal.
			g_impact->data = g_vanillaImpact->data;
			g_impact->data.orient = RE::BGSImpactData::ORIENTATION::kSurfaceNormal;
			g_impact->data.soundLevel = RE::SOUND_LEVEL::kSilent;
			g_impact->data.flags.reset(RE::BGSImpactData::IMPACT_DATA_DATA::Flag::kNoDecalData);
			g_impact->decalTextureSet = g_textureSet;
			g_impact->decalTextureSet2 = nullptr;
			g_impact->sound1 = nullptr;
			g_impact->sound2 = nullptr;
			g_impact->hazard = nullptr;

			// Decal block: vanilla values, but our size, no parallax, and the whole texture (vanilla decal textures
			// are 2x2 sheets of variants; without kNoSubtextures only one quadrant would be drawn).
			g_impact->dData = g_vanillaImpact->dData;
			auto& d = g_impact->dData.data;
			d.decalMinWidth = d.decalMaxWidth = d.decalMinHeight = d.decalMaxHeight = Settings::size;
			d.flags = static_cast<RE::DECAL_DATA_DATA::Flag>(
				(d.flags & ~RE::DECAL_DATA_DATA::kParallax) | RE::DECAL_DATA_DATA::kNoSubtextures);
			d.color = { 255, 255, 255, 255 };
			if (!g_textureSet->decalData) {
				static RE::DecalData textureSetDecal{};
				textureSetDecal = g_impact->dData;
				g_textureSet->decalData = &textureSetDecal;
			}
			logger::info("Footprint decal: depth={} shininess={} flags={:02X}", d.depth, d.shininess, static_cast<std::uint8_t>(d.flags));

			g_impactSet = CreateForm<RE::BGSImpactDataSet>();
			g_vanillaImpactSet = CreateForm<RE::BGSImpactDataSet>();
			g_testSet = CreateForm<RE::BGSImpactDataSet>();
			g_vanillaTestSet = CreateForm<RE::BGSImpactDataSet>();
			if (!g_impactSet || !g_vanillaImpactSet || !g_testSet || !g_vanillaTestSet) {
				logger::error("Could not create the footprint impact data sets");
				return false;
			}
			FillAllSet(g_testSet, g_impact);
			FillAllSet(g_vanillaTestSet, g_vanillaImpact);
			RefreshSurfaces();
			return true;
		}
	}

	std::optional<Settings::Surface> Classify(RE::MATERIAL_ID a_material)
	{
		using enum RE::MATERIAL_ID;
		using S = Settings::Surface;
		switch (a_material) {
		case kSnow:
		case kSnowStairs:
			return S::Snow;
		case kMud:
			return S::Mud;
		case kDirt:
			return S::Dirt;
		case kSand:
			return S::Sand;
		case kGravel:
			return S::Gravel;
		case kGrass:
			return S::Grass;
		case kAsh:
			return S::Ash;
		default:
			return std::nullopt;
		}
	}

	void RecordMainThread()
	{
		g_mainThread = std::this_thread::get_id();
	}

	void Install()
	{
		if (!CreateTextureSet() || !CreateImpacts()) {
			return;
		}
		const auto manager = RE::BGSFootstepManager::GetSingleton();
		if (!manager) {
			logger::error("BGSFootstepManager not found; footprints disabled");
			return;
		}
		manager->AddEventSink(FootstepSink::GetSingleton());
		logger::info("Listening for footsteps");
	}

	void RefreshSurfaces()
	{
		// Runs on the main thread (startup or the settings menu), same as every impact lookup.
		FillSoftSet(g_impactSet, g_impact);
		FillSoftSet(g_vanillaImpactSet, g_vanillaImpact);
		logger::info("Footprint surfaces: {} material types mapped", g_impactSet ? g_impactSet->impactMap.size() : 0);
	}

	void PlaceTestPrint()
	{
		SKSE::GetTaskInterface()->AddUITask([] { HandleStep(kRight, true); });
	}

	Stats GetStats()
	{
		return { g_steps.load(), g_placed.load(), g_skipped.load(), g_lastMaterial.load() };
	}
}
