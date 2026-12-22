#include "Footprints.h"

#include "Creatures.h"
#include "Particles.h"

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

		enum Kind : std::uint8_t
		{
			kBarefoot,
			kFootwear
		};

		// Looks: barefoot prints have one look for every surface; footwear prints have one per soft surface
		// (Settings::Surface order), stronger on busy mid-tone ground. See tools/make_footprints.py LOOKS.
		// One look of one print: texture set -> impact (the decal).
		struct Variant
		{
			std::string           diffuse;  // relative to Data\Textures\, as vanilla texture sets store paths
			RE::BGSTextureSet*    texture{ nullptr };
			RE::DecalData         textureDecal{};
			RE::BGSImpactData*    impact{ nullptr };
		};

		// One print (kind x foot): its looks, plus impact data sets mapping materials to the right look.
		struct Print
		{
			std::string          normal;
			std::vector<Variant> looks;
			RE::BGSImpactDataSet* soft{ nullptr };  // enabled soft materials -> snow / earth look
		};

		Print MakePrint(std::string_view a_kind, std::string_view a_side, bool a_perSurface)
		{
			const auto base = "SimpleFootprints\\"s + std::string(a_kind) + "_";
			const auto side = std::string(a_side) + ".dds";
			Print print;
			print.normal = base + std::string(a_side) + "_n.dds";
			if (a_perSurface) {
				for (const auto& info : Settings::kSurfaceInfo) {
					std::string surface = info.label;
					std::transform(surface.begin(), surface.end(), surface.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					print.looks.push_back({ base + surface + "_" + side });
				}
			} else {
				print.looks.push_back({ base + side });
			}
			return print;
		}

		// [kind][foot]. Verified in game: each foot needs the texture generated for the opposite side (whether the
		// projection or the generator's side convention is the cause doesn't matter, this pairing looks right).
		std::array<std::array<Print, 2>, 2> g_prints{ {
			{ MakePrint("barefoot", "r", false), MakePrint("barefoot", "l", false) },
			{ MakePrint("footwear", "r", true), MakePrint("footwear", "l", true) },
		} };

		// Creature prints (Creatures::kCreatureShapeFiles order): one symmetric square texture for both feet and every
		// surface. Made by tools/make_creature_prints.py.
		std::array<Print, Creatures::kCreatureShapeCount> g_creaturePrints = [] {
			std::array<Print, Creatures::kCreatureShapeCount> prints;
			for (std::size_t i = 0; i < prints.size(); ++i) {
				const auto base = "SimpleFootprints\\creature_"s + Creatures::kCreatureShapeFiles[i];
				prints[i].normal = base + "_n.dds";
				prints[i].looks.push_back({ base + ".dds" });
			}
			return prints;
		}();

		std::vector<Print*> AllPrints()
		{
			std::vector<Print*> all;
			for (auto& kind : g_prints) {
				for (auto& print : kind) {
					all.push_back(&print);
				}
			}
			for (auto& print : g_creaturePrints) {
				all.push_back(&print);
			}
			return all;
		}

		// Which of a print's looks a material uses.
		const Variant& LookFor(const Print& a_print, RE::MATERIAL_ID a_material)
		{
			if (a_print.looks.size() == 1) {
				return a_print.looks.front();
			}
			const auto surface = Classify(a_material).value_or(Settings::Surface::Dirt);
			return a_print.looks[static_cast<std::size_t>(surface)];
		}

		constexpr float kWidthRatio = 0.5f;  // textures are 1:2 (width:length)

		constexpr const char* kFootNodeNames[2]{ "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" };
		constexpr float       kPickLength = 96.0f;  // game units below the foot bone to search for ground


		std::thread::id g_mainThread;

		std::atomic<std::uint32_t>         g_steps{ 0 };
		std::atomic<std::uint32_t>         g_placed{ 0 };
		std::atomic<std::uint32_t>         g_skipped{ 0 };
		std::atomic<RE::MATERIAL_ID>       g_lastMaterial{ RE::MATERIAL_ID::kNone };
		std::atomic<std::uint32_t>         g_spaced{ 0 };
		std::atomic<Ground>                g_ground{ Ground::kUnknown };
		std::array<std::atomic<double>, 2> g_lastStepTime{};  // seconds, steady clock
		std::atomic<double>                g_lastLandingTime{ 0.0 };
		std::atomic<std::uint32_t>         g_npcPlaced{ 0 };

		// NPCs and creatures (see Creatures.h) within this distance of the player. No spacing rule or per-actor
		// memory: each step just prints and puffs, which is plenty for the background.
		constexpr float kNpcRange = 4096.0f;  // game units (~58 m)
		constexpr int   kLowerFoot = 2;       // a creature step that doesn't say which foot: the lower one

		// Main thread only.
		std::array<std::optional<RE::NiPoint3>, 2> g_lastPrintPos{};  // last placed print, for the spacing rule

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

		Kind CurrentKind(RE::Actor* a_actor)
		{
			return a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kFeet) ? kFootwear : kBarefoot;
		}

		// Ground or an object (bridge, rock, tree) under the foot: the foot bone well above the landscape means an
		// object. Exteriors only (interiors have no landscape).
		Ground GroundAt(RE::Actor* a_actor, const RE::NiPoint3& a_foot)
		{
			const auto tes = RE::TES::GetSingleton();
			float      landZ = 0.0f;
			if (!tes || !IsExterior(a_actor) || !tes->GetLandHeight(a_foot, landZ)) {
				return Ground::kUnknown;
			}
			return a_foot.z - landZ > 30.0f ? Ground::kObject : Ground::kLandscape;
		}

		// The engine casts from the foot bone straight down and places the set's decal for the material hit.
		// a_size scales the player's print length; a_widthRatio is width : length.
		bool PlayPrint(RE::Actor* a_actor, Print& a_print, const char* a_footNode, float a_size, float a_widthRatio)
		{
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			const auto set = a_print.soft;
			if (!impacts || !set) {
				return false;
			}
			const float length = Settings::size * a_size;
			for (auto& look : a_print.looks) {
				if (look.impact) {
					auto& d = look.impact->dData.data;
					d.decalMinHeight = d.decalMaxHeight = length;
					d.decalMinWidth = d.decalMaxWidth = length * a_widthRatio;
				}
			}
			RE::NiPoint3 down{ 0.0f, 0.0f, -1.0f };
			return impacts->PlayImpactEffect(a_actor, set, a_footNode, down, kPickLength, false, false);
		}

		bool PlayAtFoot(RE::Actor* a_actor, Foot a_foot)
		{
			return PlayPrint(a_actor, g_prints[CurrentKind(a_actor)][a_foot], kFootNodeNames[a_foot], 1.0f, kWidthRatio);
		}

		void HandleStep(Foot a_foot)
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell() || !player->Get3D(false)) {
				return;
			}
			const auto footName = a_foot == kLeft ? "L" : "R";
			const auto pos = FootPosition(player, a_foot);
			const auto land = LandMaterialAt(player, pos);
			g_lastMaterial = land;
			g_ground = GroundAt(player, pos);

			Particles::OnStep(player, kFootNodeNames[a_foot], CurrentKind(player) == kBarefoot, false);
			if (const auto& lastPrint = g_lastPrintPos[a_foot]) {
				const float d = HorizontalDistance(*lastPrint, pos);
				if (d < Settings::minSpacing) {
					++g_spaced;
					logger::debug("  [{}] {:.1f} units from last print (< {:.0f}), spaced out", footName, d, Settings::minSpacing.load());
					return;
				}
			}

			const bool played = PlayAtFoot(player, a_foot);
			if (played) {
				++g_placed;
				g_lastPrintPos[a_foot] = pos;
			} else {
				++g_skipped;
			}
			logger::debug("  [{}] {} footprint: land material {} -> {}{}", footName, CurrentKind(player) == kFootwear ? "footwear" : "barefoot",
				RE::MaterialIDToString(land), played ? "placed" : "not placed (hard ground)",
				std::this_thread::get_id() == g_mainThread ? "" : "  [NOT MAIN THREAD]");
		}

		// An NPC's or creature's step: print and puff, if it's still loaded by the time this main-thread task runs.
		// a_foot: kLeft, kRight or kLowerFoot. Missing bones (an unexpected skeleton) mean nothing happens.
		void HandleNpcStep(const RE::ActorHandle& a_handle, const Creatures::Profile* a_profile, int a_foot)
		{
			const auto actor = a_handle.get();
			const auto root = actor ? actor->Get3D(false) : nullptr;
			if (!root || !actor->GetParentCell() || actor->IsGhost()) {
				return;
			}
			const auto& profile = *a_profile;
			RE::NiAVObject* nodes[2]{ root->GetObjectByName(profile.feet[0]), root->GetObjectByName(profile.feet[1]) };
			int foot = a_foot;
			if (foot == kLowerFoot) {
				if (!nodes[0] || !nodes[1]) {
					return;
				}
				foot = nodes[0]->world.translate.z <= nodes[1]->world.translate.z ? kLeft : kRight;
			}
			if (!nodes[foot]) {
				return;
			}

			using enum Creatures::Shape;
			Print* print = nullptr;
			float  width = 1.0f;
			bool   barefoot = false;
			switch (profile.shape) {
			case kHumanoid:
				barefoot = CurrentKind(actor.get()) == Kind::kBarefoot;
				print = &g_prints[barefoot ? Kind::kBarefoot : Kind::kFootwear][foot];
				width = kWidthRatio;
				break;
			case kFootwear:
				print = &g_prints[Kind::kFootwear][foot];
				width = kWidthRatio;
				break;
			case kBarefoot:
				print = &g_prints[Kind::kBarefoot][foot];
				width = kWidthRatio;
				break;
			default:
				print = &g_creaturePrints[static_cast<std::size_t>(profile.shape) - static_cast<std::size_t>(kHorseHoof)];
				break;
			}

			if (profile.puff != Creatures::Puff::kNone) {
				const bool lowEnd = profile.puff == Creatures::Puff::kSmall || barefoot;
				Particles::OnStep(actor.get(), profile.feet[foot], lowEnd, profile.flagSpeed);
			}
			if (PlayPrint(actor.get(), *print, profile.feet[foot], Creatures::SizeOf(actor.get(), profile), width)) {
				++g_npcPlaced;
			}
		}

		// Worker thread: whether an NPC's or creature's footstep is wanted, and which foot it is.
		std::optional<int> NpcFoot(RE::Actor* a_actor, std::string_view a_tag, const Creatures::Profile*& a_profile)
		{
			if (!Settings::npcFootprints || ContainsNoCase(a_tag, "jump")) {
				return std::nullopt;
			}
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || a_actor->GetPosition().GetSquaredDistance(player->GetPosition()) > kNpcRange * kNpcRange) {
				return std::nullopt;
			}
			a_profile = Creatures::Find(a_actor);
			if (!a_profile) {
				return std::nullopt;
			}
			switch (a_profile->tags) {
			case Creatures::Tags::kLeftRight:
				if (const auto foot = FootFromTag(a_tag)) {
					return static_cast<int>(*foot);
				}
				return std::nullopt;
			case Creatures::Tags::kFront:  // ("FootFornt" is a vanilla typo in some deer animations)
				return ContainsNoCase(a_tag, "front") || ContainsNoCase(a_tag, "fornt") ? std::optional<int>(kLowerFoot) : std::nullopt;
			default:
				return kLowerFoot;
			}
		}

		// Landing from a jump: both feet print (no spacing rule) and, if enabled, a landing puff at each.
		void HandleLanding()
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell() || !player->Get3D(false)) {
				return;
			}
			for (const auto foot : { kLeft, kRight }) {
				const auto pos = FootPosition(player, foot);
				if (PlayAtFoot(player, foot)) {
					++g_placed;
					g_lastPrintPos[foot] = pos;
				}
			}
			Particles::OnLanding(player, kFootNodeNames);
			logger::debug("Landing");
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
				if (!actor) {
					return RE::BSEventNotifyControl::kContinue;
				}
				const std::string_view tag = a_event->tag.c_str();
				if (!actor->IsPlayerRef()) {
					const Creatures::Profile* profile = nullptr;
					if (const auto foot = NpcFoot(actor.get(), tag, profile)) {
						SKSE::GetTaskInterface()->AddUITask([h = a_event->actor, profile, f = *foot] { HandleNpcStep(h, profile, f); });
					}
					return RE::BSEventNotifyControl::kContinue;
				}

				++g_steps;
				const double           now = NowSeconds();
				if (ContainsNoCase(tag, "JumpDown")) {  // landing from a jump or fall
					if (now - g_lastLandingTime.load() > 0.3) {
						g_lastLandingTime = now;
						SKSE::GetTaskInterface()->AddUITask([] { HandleLanding(); });
					}
					return RE::BSEventNotifyControl::kContinue;
				}
				const auto foot = FootFromTag(tag);
				if (!foot) {
					logger::debug("Step '{}' (no foot, ignored)", tag);
					return RE::BSEventNotifyControl::kContinue;
				}

				auto&        last = g_lastStepTime[*foot];
				if (now - last.load() < Settings::minStepInterval) {
					logger::debug("Step '{}' throttled", tag);
					return RE::BSEventNotifyControl::kContinue;
				}
				last = now;

				logger::debug("Step '{}'", tag);
				// Footstep events arrive on animation worker threads; the impact is played on the main thread.
				SKSE::GetTaskInterface()->AddUITask([f = *foot] { HandleStep(f); });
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

		bool CreateTextureSets()
		{
			using Tex = RE::BSTextureSet::Texture;

			const auto vanilla = FindVanillaDecalSet();
			const auto prefix = vanilla ? CalibratePathPrefix(vanilla) : std::nullopt;
			for (const auto print : AllPrints()) {
				for (auto& look : print->looks) {
					look.texture = CreateForm<RE::BGSTextureSet>();
					if (!look.texture) {
						logger::error("Could not create a footprint texture set");
						return false;
					}
					look.texture->SetTexturePath(Tex::kDiffuse, look.diffuse.c_str());
					look.texture->SetTexturePath(Tex::kNormal, print->normal.c_str());
					if (prefix) {
						look.texture->textureFileIDs[Tex::kDiffuse].GenerateFromPath((*prefix + look.diffuse).c_str());
						look.texture->textureFileIDs[Tex::kNormal].GenerateFromPath((*prefix + print->normal).c_str());
					}
				}
			}
			logger::info("Footprint texture sets ready");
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

		// Maps every enabled soft material type to each print's look for it. Main thread only.
		void FillSets()
		{
			for (const auto print : AllPrints()) {
				if (!print->soft) {
					continue;
				}
				print->soft->impactMap.clear();
				for (const auto type : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSMaterialType>()) {
					const auto surface = type ? Classify(type->materialID) : std::nullopt;
					if (surface && Settings::IsOn(*surface)) {
						if (const auto impact = LookFor(*print, type->materialID).impact) {
							print->soft->impactMap.insert_or_assign(type, impact);
						}
					}
				}
			}
			const auto set = g_prints[0][0].soft;
			logger::info("Footprint surfaces: {} material types mapped", set ? set->impactMap.size() : 0);
		}

		bool CreateImpacts()
		{
			const auto vanilla = FindVanillaDecalImpact();
			if (!vanilla) {
				logger::error("No vanilla decal impact found to base footprints on");
				return false;
			}
			logger::info("Footprint impact based on vanilla decal impact {:08X}", vanilla->GetFormID());

			for (const auto printPtr : AllPrints()) {
				auto& print = *printPtr;
				print.soft = CreateForm<RE::BGSImpactDataSet>();
				if (!print.soft) {
					logger::error("Could not create the footprint impact data sets");
					return false;
				}
				for (auto& look : print.looks) {
					const auto impact = look.impact = CreateForm<RE::BGSImpactData>();
					if (!impact) {
						logger::error("Could not create a footprint impact");
						return false;
					}
					// Vanilla placement settings; no model, sound or hazard, just our decal.
					impact->data = vanilla->data;
					impact->data.orient = RE::BGSImpactData::ORIENTATION::kSurfaceNormal;
					impact->data.soundLevel = RE::SOUND_LEVEL::kSilent;
					impact->data.flags.reset(RE::BGSImpactData::IMPACT_DATA_DATA::Flag::kNoDecalData);
					impact->decalTextureSet = look.texture;
					impact->decalTextureSet2 = nullptr;
					impact->sound1 = nullptr;
					impact->sound2 = nullptr;
					impact->hazard = nullptr;

					// Decal block: vanilla values with our size, no parallax, low shininess, and the whole texture
					// (vanilla decal textures are 2x2 sheets of variants; without kNoSubtextures only one quadrant shows).
					impact->dData = vanilla->dData;
					auto& d = impact->dData.data;
					d.decalMinHeight = d.decalMaxHeight = Settings::size;
					d.decalMinWidth = d.decalMaxWidth = Settings::size * kWidthRatio;
					d.shininess = 10.0f;
					d.flags = static_cast<RE::DECAL_DATA_DATA::Flag>(
						(d.flags & ~RE::DECAL_DATA_DATA::kParallax) | RE::DECAL_DATA_DATA::kNoSubtextures);
					d.color = { 255, 255, 255, 255 };
					look.textureDecal = impact->dData;
					look.texture->decalData = &look.textureDecal;
				}
			}
			const auto& d = g_prints[0][0].looks.front().impact->dData.data;
			logger::info("Footprint decals: depth={} flags={:02X}", d.depth, static_cast<std::uint8_t>(d.flags));
			FillSets();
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
		if (!CreateTextureSets() || !CreateImpacts()) {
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
		SKSE::GetTaskInterface()->AddUITask([] { FillSets(); });
	}

	Stats GetStats()
	{
		return { g_steps.load(), g_placed.load(), g_skipped.load(), g_spaced.load(), g_lastMaterial.load(), g_ground.load(), g_npcPlaced.load() };
	}
}
