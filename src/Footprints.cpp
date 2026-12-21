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

		RE::BGSImpactData*    g_impact = nullptr;     // our footprint decal
		RE::BGSImpactDataSet* g_impactSet = nullptr;  // enabled soft materials -> g_impact
		RE::BGSImpactDataSet* g_testSet = nullptr;    // every material -> g_impact (debug buttons)

		std::thread::id g_mainThread;

		std::atomic<std::uint32_t>         g_steps{ 0 };
		std::atomic<std::uint32_t>         g_placed{ 0 };
		std::atomic<std::uint32_t>         g_skipped{ 0 };
		std::atomic<RE::MATERIAL_ID>       g_lastMaterial{ RE::MATERIAL_ID::kNone };
		std::atomic<std::uint32_t>         g_spaced{ 0 };
		std::array<std::atomic<double>, 2> g_lastStepTime{};  // seconds, steady clock

		// Main thread only (HandleStep and the menu both run there).
		constexpr std::size_t                        kStrideHistory = 8;
		std::array<std::optional<RE::NiPoint3>, 2>   g_lastStepPos{};   // every step, for the stride readout
		std::array<std::optional<RE::NiPoint3>, 2>   g_lastPrintPos{};  // last placed print, for the spacing rule
		std::array<std::array<float, kStrideHistory>, 2> g_strides{};
		std::array<std::size_t, 2>                   g_strideCount{};

		float HorizontalDistance(const RE::NiPoint3& a, const RE::NiPoint3& b)
		{
			return std::hypot(a.x - b.x, a.y - b.y);
		}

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

		RE::NiPoint3 FootPosition(RE::Actor* a_actor, Foot a_foot)
		{
			if (const auto root = a_actor->Get3D(false)) {
				if (const auto node = root->GetObjectByName(kFootNodeNames[a_foot])) {
					return node->world.translate;
				}
			}
			return a_actor->GetPosition();
		}

		bool IsExterior(RE::Actor* a_actor)
		{
			const auto cell = a_actor->GetParentCell();
			return cell && !cell->IsInteriorCell();
		}

		// Diagnostic only: landscape material under the foot (safe; exteriors only).
		RE::MATERIAL_ID LandMaterialAt(RE::Actor* a_actor, const RE::NiPoint3& a_pos)
		{
			const auto tes = RE::TES::GetSingleton();
			return tes && IsExterior(a_actor) ? tes->GetLandMaterialType(a_pos) : RE::MATERIAL_ID::kNone;
		}

		// The engine casts from the foot bone along a_direction and places the set's decal for the material hit.
		bool PlayAtFoot(RE::Actor* a_actor, Foot a_foot, RE::BGSImpactDataSet* a_set, RE::NiPoint3 a_direction, float a_length)
		{
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			if (!impacts || !a_set) {
				return false;
			}
			if (g_impact) {
				auto& d = g_impact->dData.data;
				d.decalMinWidth = d.decalMaxWidth = d.decalMinHeight = d.decalMaxHeight = Settings::size;
			}
			return impacts->PlayImpactEffect(a_actor, a_set, kFootNodeNames[a_foot], a_direction, a_length, false, false);
		}

		void RecordStride(Foot a_foot, const RE::NiPoint3& a_pos)
		{
			if (const auto& last = g_lastStepPos[a_foot]) {
				const float d = HorizontalDistance(*last, a_pos);
				if (d < 400.0f) {  // ignore teleports and load screens
					g_strides[a_foot][g_strideCount[a_foot]++ % kStrideHistory] = d;
				}
			}
			g_lastStepPos[a_foot] = a_pos;
		}

		void HandleStep(Foot a_foot, bool a_test)
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell() || !player->Get3D(false)) {
				return;
			}
			const auto footName = a_foot == kLeft ? "L" : "R";
			const auto pos = FootPosition(player, a_foot);
			const auto land = LandMaterialAt(player, pos);
			g_lastMaterial = land;

			if (!a_test) {
				RecordStride(a_foot, pos);
				if (const auto& lastPrint = g_lastPrintPos[a_foot]) {
					const float d = HorizontalDistance(*lastPrint, pos);
					if (d < Settings::minSpacing) {
						++g_spaced;
						logger::debug("  [{}] {:.1f} units from last print (< {:.0f}), spaced out", footName, d, Settings::minSpacing.load());
						return;
					}
				}
			}

			const bool played = PlayAtFoot(player, a_foot, a_test ? g_testSet : g_impactSet, { 0.0f, 0.0f, -1.0f }, kPickLength);
			if (played) {
				++g_placed;
				if (!a_test) {
					g_lastPrintPos[a_foot] = pos;
				}
			} else {
				++g_skipped;
			}
			logger::debug("  [{}] {}: land material {} -> {}{}", footName, a_test ? "test print" : "footprint",
				RE::MaterialIDToString(land), played ? "placed" : "not placed (hard ground)",
				std::this_thread::get_id() == g_mainThread ? "" : "  [NOT MAIN THREAD]");
		}

		// Debug: one print under the right foot and one fMinSpacing straight ahead of it.
		void SpacingPreview()
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			const auto tes = RE::TES::GetSingleton();
			if (!player || !tes || !player->GetParentCell() || !player->Get3D(false)) {
				return;
			}
			const auto foot = FootPosition(player, kRight);
			// Foot bone height above the ground, so an angled ray can land exactly `spacing` ahead.
			float height = 12.0f;
			float groundZ = 0.0f;
			if (IsExterior(player) && tes->GetLandHeight(foot, groundZ) && foot.z - groundZ > 1.0f && foot.z - groundZ < 80.0f) {
				height = foot.z - groundZ;
			}
			const float        heading = player->GetAngleZ();
			const RE::NiPoint3 forward{ std::sin(heading), std::cos(heading), 0.0f };
			const float        spacing = Settings::minSpacing;

			const bool first = PlayAtFoot(player, kRight, g_testSet, { 0.0f, 0.0f, -1.0f }, kPickLength);
			bool       second = first;
			if (spacing > 0.5f) {
				RE::NiPoint3 dir = forward * spacing + RE::NiPoint3{ 0.0f, 0.0f, -height };
				const float  length = dir.Length();
				dir = dir * (1.0f / length);
				second = PlayAtFoot(player, kRight, g_testSet, dir, length * 1.5f + 16.0f);
			}
			logger::debug("Spacing preview: {:.0f} units, foot {:.1f} above ground -> {} / {}", spacing, height,
				first ? "placed" : "missed", second ? "placed" : "missed");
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
			const auto vanilla = FindVanillaDecalImpact();
			if (!vanilla) {
				logger::error("No vanilla decal impact found to base footprints on");
				return false;
			}
			logger::info("Footprint impact based on vanilla decal impact {:08X}", vanilla->GetFormID());

			g_impact = CreateForm<RE::BGSImpactData>();
			if (!g_impact) {
				logger::error("Could not create the footprint impact");
				return false;
			}
			// Vanilla placement settings; no model, sound or hazard, just our decal.
			g_impact->data = vanilla->data;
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
			g_impact->dData = vanilla->dData;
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
			g_testSet = CreateForm<RE::BGSImpactDataSet>();
			if (!g_impactSet || !g_testSet) {
				logger::error("Could not create the footprint impact data sets");
				return false;
			}
			FillAllSet(g_testSet, g_impact);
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
		logger::info("Footprint surfaces: {} material types mapped", g_impactSet ? g_impactSet->impactMap.size() : 0);
	}

	void PlaceTestPrint()
	{
		SKSE::GetTaskInterface()->AddUITask([] { HandleStep(kRight, true); });
	}

	void PlaceSpacingPreview()
	{
		SKSE::GetTaskInterface()->AddUITask([] { SpacingPreview(); });
	}

	Stats GetStats()
	{
		Stats stats{ g_steps.load(), g_placed.load(), g_skipped.load(), g_spaced.load(), g_lastMaterial.load() };
		for (std::size_t f = 0; f < 2; ++f) {
			const auto n = std::min(g_strideCount[f], kStrideHistory);
			if (n == 0) {
				continue;
			}
			stats.lastStride[f] = g_strides[f][(g_strideCount[f] - 1) % kStrideHistory];
			stats.minStride[f] = *std::min_element(g_strides[f].begin(), g_strides[f].begin() + n);
		}
		return stats;
	}
}
