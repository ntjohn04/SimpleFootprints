#include "Footprints.h"

#include "Particles.h"

#include <chrono>
#include <cstring>
#include <thread>
#include <unordered_set>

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
			RE::BGSImpactDataSet*           soft{ nullptr };  // enabled soft materials -> snow / earth look
			RE::BGSImpactDataSet*           all{ nullptr };   // every material -> snow / earth look (debug buttons)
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

		// Which of a print's looks a material uses. Hard materials (only in the debug "all" sets) use dirt's.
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

		Kind CurrentKind(RE::Actor* a_actor)
		{
			return a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kFeet) ? kFootwear : kBarefoot;
		}

		// The engine casts from the foot bone along a_direction and places the set's decal for the material hit.
		bool PlayAtFoot(RE::Actor* a_actor, Foot a_foot, bool a_anySurface, RE::NiPoint3 a_direction, float a_length)
		{
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			auto&      print = g_prints[CurrentKind(a_actor)][a_foot];
			const auto set = a_anySurface ? print.all : print.soft;
			if (!impacts || !set) {
				return false;
			}
			for (auto& look : print.looks) {
				if (look.impact) {
					auto& d = look.impact->dData.data;
					d.decalMinHeight = d.decalMaxHeight = Settings::size;
					d.decalMinWidth = d.decalMaxWidth = Settings::size * kWidthRatio;
				}
			}
			return impacts->PlayImpactEffect(a_actor, set, kFootNodeNames[a_foot], a_direction, a_length, false, false);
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
				Particles::OnStep(player, pos, kFootNodeNames[a_foot], land);  // footstep puffs (lab stage)
				if (const auto& lastPrint = g_lastPrintPos[a_foot]) {
					const float d = HorizontalDistance(*lastPrint, pos);
					if (d < Settings::minSpacing) {
						++g_spaced;
						logger::debug("  [{}] {:.1f} units from last print (< {:.0f}), spaced out", footName, d, Settings::minSpacing.load());
						return;
					}
				}
			}

			const bool played = PlayAtFoot(player, a_foot, a_test, { 0.0f, 0.0f, -1.0f }, kPickLength);
			if (played) {
				++g_placed;
				if (!a_test) {
					g_lastPrintPos[a_foot] = pos;
				}
			} else {
				++g_skipped;
			}
			logger::debug("  [{}] {} {}: land material {} -> {}{}", footName, CurrentKind(player) == kFootwear ? "footwear" : "barefoot",
				a_test ? "test print" : "footprint",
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

			const bool first = PlayAtFoot(player, kRight, true, { 0.0f, 0.0f, -1.0f }, kPickLength);
			bool       second = first;
			if (spacing > 0.5f) {
				RE::NiPoint3 dir = forward * spacing + RE::NiPoint3{ 0.0f, 0.0f, -height };
				const float  length = dir.Length();
				dir = dir * (1.0f / length);
				second = PlayAtFoot(player, kRight, true, dir, length * 1.5f + 16.0f);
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

		bool CreateTextureSets()
		{
			using Tex = RE::BSTextureSet::Texture;

			const auto vanilla = FindVanillaDecalSet();
			const auto prefix = vanilla ? CalibratePathPrefix(vanilla) : std::nullopt;
			for (auto& kind : g_prints) {
				for (auto& print : kind) {
					for (auto& look : print.looks) {
						look.texture = CreateForm<RE::BGSTextureSet>();
						if (!look.texture) {
							logger::error("Could not create a footprint texture set");
							return false;
						}
						look.texture->SetTexturePath(Tex::kDiffuse, look.diffuse.c_str());
						look.texture->SetTexturePath(Tex::kNormal, print.normal.c_str());
						if (prefix) {
							look.texture->textureFileIDs[Tex::kDiffuse].GenerateFromPath((*prefix + look.diffuse).c_str());
							look.texture->textureFileIDs[Tex::kNormal].GenerateFromPath((*prefix + print.normal).c_str());
						}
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

		// Maps material types to the print's snow or earth look; a_softOnly limits it to enabled soft surfaces.
		void FillSet(RE::BGSImpactDataSet* a_set, const Print& a_print, bool a_softOnly)
		{
			if (!a_set) {
				return;
			}
			a_set->impactMap.clear();
			for (const auto type : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSMaterialType>()) {
				if (!type) {
					continue;
				}
				if (a_softOnly) {
					const auto surface = Classify(type->materialID);
					if (!surface || !Settings::IsOn(*surface)) {
						continue;
					}
				}
				if (const auto impact = LookFor(a_print, type->materialID).impact) {
					a_set->impactMap.insert_or_assign(type, impact);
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

			for (auto& kind : g_prints) {
				for (auto& print : kind) {
					print.soft = CreateForm<RE::BGSImpactDataSet>();
					print.all = CreateForm<RE::BGSImpactDataSet>();
					if (!print.soft || !print.all) {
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
					FillSet(print.all, print, false);
				}
			}
			const auto& d = g_prints[0][0].looks.front().impact->dData.data;
			logger::info("Footprint decals: depth={} flags={:02X}", d.depth, static_cast<std::uint8_t>(d.flags));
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
		// Runs on the main thread (startup or the settings menu), same as every impact lookup.
		for (auto& kind : g_prints) {
			for (auto& print : kind) {
				FillSet(print.soft, print, true);
			}
		}
		const auto set = g_prints[0][0].soft;
		logger::info("Footprint surfaces: {} material types mapped", set ? set->impactMap.size() : 0);
	}

	void PlaceTestPrint()
	{
		SKSE::GetTaskInterface()->AddUITask([] { HandleStep(kRight, true); });
	}

	void PlaceSpacingPreview()
	{
		SKSE::GetTaskInterface()->AddUITask([] { SpacingPreview(); });
	}

	void ClearAll()
	{
		SKSE::GetTaskInterface()->AddUITask([] {
			const auto decals = RE::BGSDecalManager::GetSingleton();
			if (!decals) {
				return;
			}
			std::unordered_set<const RE::BGSTextureSet*> ours;
			for (const auto& kind : g_prints) {
				for (const auto& print : kind) {
					for (const auto& look : print.looks) {
						ours.insert(look.texture);
					}
				}
			}
			// Our decals are found by texture set and marked expired; the engine then removes them as it does any
			// decal whose time is up. No tracking of our own.
			int found = 0;
			const auto expire = [&](RE::BSTempEffect* a_effect) {
				if (!a_effect) {
					return;
				}
				const RE::BGSTextureSet* texture = nullptr;
				switch (a_effect->GetType()) {
				case RE::TEMP_EFFECT_TYPE::kDecal:
					texture = static_cast<RE::BSTempEffectSimpleDecal*>(a_effect)->textureSet;
					break;
				case RE::TEMP_EFFECT_TYPE::kGeometryDecal:
					texture = static_cast<RE::BSTempEffectGeometryDecal*>(a_effect)->texSet;
					break;
				default:
					return;
				}
				if (ours.contains(texture)) {
					if (found == 0) {
						logger::debug("  clearing: first footprint has age {:.1f} / lifetime {:.1f}", a_effect->age, a_effect->lifetime);
					}
					a_effect->lifetime = 0.001f;
					a_effect->age = 1.0f;
					++found;
				}
			};
			for (const auto& effect : decals->decals) {
				expire(effect.get());
			}
			for (const auto& effect : decals->simpleDecals) {
				expire(effect.get());
			}
			logger::info("Clear footprints: {} marked expired ({} decals, {} simple decals in the manager)", found,
				decals->decals.size(), decals->simpleDecals.size());
		});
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
