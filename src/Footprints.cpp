#include "Footprints.h"

#include <chrono>
#include <cstring>
#include <xmmintrin.h>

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

		RE::BGSTextureSet* g_textureSet = nullptr;
		RE::BGSTextureSet* g_vanillaSet = nullptr;  // a vanilla decal texture set, for comparison and debugging
		RE::DecalData      g_decalData{};

		std::atomic<std::uint32_t>         g_steps{ 0 };
		std::atomic<std::uint32_t>         g_placed{ 0 };
		std::atomic<std::uint32_t>         g_skipped{ 0 };
		std::atomic<RE::MATERIAL_ID>       g_lastMaterial{ RE::MATERIAL_ID::kNone };
		std::array<std::atomic<double>, 2> g_lastStepTime{};  // seconds, steady clock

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

		RE::NiPoint3 ToNi(const RE::hkVector4& a_v)
		{
			alignas(16) float f[4];
			_mm_store_ps(f, a_v.quad);
			return { f[0], f[1], f[2] };
		}

		// World position of the foot bone, falling back to a sideways offset from the actor's origin.
		RE::NiPoint3 FootPosition(RE::Actor* a_actor, Foot a_foot)
		{
			static const RE::BSFixedString kFootNodes[2]{ "NPC L Foot [Lft ]"sv, "NPC R Foot [Rft ]"sv };
			if (const auto root = a_actor->Get3D(false)) {
				if (const auto node = root->GetObjectByName(kFootNodes[a_foot])) {
					return node->world.translate;
				}
			}
			const float        heading = a_actor->GetAngleZ();
			const RE::NiPoint3 right{ std::cos(heading), -std::sin(heading), 0.0f };
			return a_actor->GetPosition() + right * (a_foot == kLeft ? -7.0f : 7.0f);
		}

		struct GroundHit
		{
			RE::NiPoint3    point;
			RE::NiPoint3    normal;
			RE::NiAVObject* object{ nullptr };
			RE::TESObjectREFR* ref{ nullptr };
			RE::MATERIAL_ID material{ RE::MATERIAL_ID::kNone };
			const char*     materialSource{ "none" };
		};

		// Casts a short ray down through the foot and reads the material of the exact triangle it hits.
		std::optional<GroundHit> CastToGround(RE::Actor* a_actor, const RE::NiPoint3& a_foot)
		{
			const auto tes = RE::TES::GetSingleton();
			if (!tes) {
				return std::nullopt;
			}
			const RE::NiPoint3 from = a_foot + RE::NiPoint3{ 0.0f, 0.0f, 30.0f };
			const RE::NiPoint3 to = a_foot - RE::NiPoint3{ 0.0f, 0.0f, 60.0f };
			const float        scale = RE::bhkWorld::GetWorldScale();

			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(from * scale);
			pick.rayInput.to = RE::hkVector4(to * scale);
			RE::CFilter filter{};
			a_actor->GetCollisionFilterInfo(filter);
			filter.SetCollisionLayer(RE::COL_LAYER::kLOS);  // keeps the actor's group, so the ray ignores the actor
			pick.rayInput.filterInfo = filter;

			const auto object = tes->Pick(pick);
			if (!object || !pick.rayOutput.HasHit()) {
				return std::nullopt;
			}

			GroundHit hit;
			hit.object = object;
			hit.ref = object->GetUserData();
			hit.point = from + (to - from) * pick.rayOutput.hitFraction;
			hit.normal = ToNi(pick.rayOutput.normal);
			if (hit.normal.SqrLength() < 0.01f) {
				hit.normal = { 0.0f, 0.0f, 1.0f };
			}

			// 1) The hit shape's per-triangle material: what the engine itself uses for footstep sounds.
			if (const auto collidable = pick.rayOutput.rootCollidable) {
				if (const auto shape = collidable->GetShape(); shape && shape->userData) {
					hit.material = shape->userData->GetMaterialID(pick.rayOutput.shapeKeys[0]);
					hit.materialSource = "shape";
				}
			}
			// 2) Landscape texture material.
			if (hit.material == RE::MATERIAL_ID::kNone && !hit.ref) {
				hit.material = tes->GetLandMaterialType(hit.point);
				hit.materialSource = "land";
			}
			// 3) Last resort: the character controller's contact surface.
			if (hit.material == RE::MATERIAL_ID::kNone) {
				if (const auto controller = a_actor->GetCharController()) {
					hit.material = controller->surfaceMaterial;
					hit.materialSource = "controller";
				}
			}
			return hit;
		}

		void ApplyFootprint(RE::Actor* a_actor, const GroundHit& a_hit, const char* a_footName)
		{
			const auto decals = RE::BGSDecalManager::GetSingleton();
			const auto texSet = Settings::debugVanillaTexture && g_vanillaSet ? g_vanillaSet : g_textureSet;
			if (!decals || !texSet) {
				return;
			}

			RE::DECAL_CREATION_DATA data{};
			data.origin = a_hit.point;
			data.direction = Settings::debugFlipDirection ? -a_hit.normal : a_hit.normal;
			data.surfaceNormal = a_hit.normal;
			if (a_hit.ref) {
				data.objRef = a_hit.ref->GetHandle();
			}
			data.avObj = RE::NiPointer<RE::NiAVObject>(a_hit.object);
			data.texSet = texSet;
			data.width = Settings::size;
			data.height = Settings::size;
			data.depth = 16.0f;
			data.rotation.SetEulerAnglesXYZ(0.0f, 0.0f, a_actor->GetAngleZ());
			data.parentCell = a_actor->GetParentCell();
			data.angleThreshold = 60.0f;
			data.unkBB = 1;  // skip the decal-LOD distance gate: prints are always near the player

			const auto countBefore = decals->decalCount;
			const auto simpleBefore = decals->simpleDecals.size();
			const auto allBefore = decals->decals.size();
			decals->ApplyDecal(data, true);
			const bool grew = decals->decalCount > countBefore || decals->simpleDecals.size() > simpleBefore ||
			                  decals->decals.size() > allBefore;
			if (grew) {
				++g_placed;
			}
			logger::debug("  [{}] decal ({}{}) on '{}' -> count {}->{} simple {}->{} temp {}->{}{}", a_footName,
				texSet == g_vanillaSet ? "vanilla tex" : "our tex", Settings::debugFlipDirection ? ", flipped" : "",
				a_hit.object->name.c_str(), countBefore, decals->decalCount, simpleBefore, decals->simpleDecals.size(),
				allBefore, decals->decals.size(), grew ? "  ACCEPTED" : "  (no change)");
		}

		void HandleStep(Foot a_foot, bool a_force)
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell()) {
				return;
			}
			const auto footName = a_foot == kLeft ? "L" : "R";
			const auto foot = FootPosition(player, a_foot);
			const auto hit = CastToGround(player, foot);
			if (!hit) {
				logger::debug("  [{}] no ground hit below foot ({:.0f},{:.0f},{:.0f})", footName, foot.x, foot.y, foot.z);
				return;
			}
			g_lastMaterial = hit->material;

			const auto surface = Classify(hit->material);
			const bool wanted = a_force || (surface && Settings::IsOn(*surface));
			logger::debug("  [{}] ground '{}' ref {:08X} material={} (from {}) at ({:.0f},{:.0f},{:.0f}) normal ({:.2f},{:.2f},{:.2f}) -> {}",
				footName, hit->object->name.c_str(), hit->ref ? hit->ref->GetFormID() : 0,
				RE::MaterialIDToString(hit->material), hit->materialSource, hit->point.x, hit->point.y, hit->point.z,
				hit->normal.x, hit->normal.y, hit->normal.z,
				a_force ? "forced test print" : (wanted ? "footprint" : (surface ? "surface off" : "hard, skip")));
			if (!wanted) {
				++g_skipped;
				return;
			}
			ApplyFootprint(player, *hit, footName);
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
				// Footstep events arrive on animation worker threads; raycast and decal on the main thread.
				SKSE::GetTaskInterface()->AddTask([f = *foot] { HandleStep(f, false); });
				return RE::BSEventNotifyControl::kContinue;
			}
		};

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
			logger::info("Vanilla decal set {:08X}: '{}' stored ID file={:08X} ext='{:.4s}' dir={:08X}",
				a_vanilla->GetFormID(), path, stored.file, stored.ext, stored.dir);
			for (const auto prefix : { "", "textures\\", "Textures\\", "data\\textures\\" }) {
				RE::BSResource::ID id{};
				id.GenerateFromPath((std::string(prefix) + path).c_str());
				if (SameID(id, stored)) {
					logger::info("Texture ID matches with prefix '{}'", prefix);
					return std::string(prefix);
				}
			}
			logger::warn("No texture path prefix reproduces the vanilla ID; leaving our IDs as the engine set them");
			return std::nullopt;
		}

		bool CreateTextureSet()
		{
			using Tex = RE::BSTextureSet::Texture;

			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::BGSTextureSet>();
			g_textureSet = factory ? factory->Create() : nullptr;
			if (!g_textureSet) {
				logger::error("Could not create the footprint texture set");
				return false;
			}
			g_textureSet->SetTexturePath(Tex::kDiffuse, kDiffuse);
			g_textureSet->SetTexturePath(Tex::kNormal, kNormal);

			g_vanillaSet = FindVanillaDecalSet();
			if (g_vanillaSet) {
				// Same decal settings block every vanilla decal texture set carries, without parallax.
				g_decalData = *g_vanillaSet->decalData;
				auto& d = g_decalData.data;
				d.decalMinWidth = d.decalMaxWidth = d.decalMinHeight = d.decalMaxHeight = Settings::size;
				d.flags = static_cast<RE::DECAL_DATA_DATA::Flag>(d.flags & ~RE::DECAL_DATA_DATA::kParallax);
				g_textureSet->decalData = &g_decalData;
				logger::info("Vanilla decal data: depth={} shininess={} flags={:02X} color=({},{},{},{})", d.depth,
					d.shininess, static_cast<std::uint8_t>(d.flags), d.color.red, d.color.green, d.color.blue, d.color.alpha);

				const auto& before = g_textureSet->textureFileIDs[Tex::kDiffuse];
				logger::info("Our diffuse ID after SetTexturePath: file={:08X} ext='{:.4s}' dir={:08X}", before.file, before.ext, before.dir);
				if (const auto prefix = CalibratePathPrefix(g_vanillaSet)) {
					g_textureSet->textureFileIDs[Tex::kDiffuse].GenerateFromPath((*prefix + kDiffuse).c_str());
					g_textureSet->textureFileIDs[Tex::kNormal].GenerateFromPath((*prefix + kNormal).c_str());
					const auto& after = g_textureSet->textureFileIDs[Tex::kDiffuse];
					logger::info("Our diffuse ID now: file={:08X} ext='{:.4s}' dir={:08X}", after.file, after.ext, after.dir);
				}
			} else {
				logger::warn("No vanilla decal texture set found to copy decal data from");
			}

			const auto diffuse = g_textureSet->GetTexturePath(Tex::kDiffuse);
			logger::info("Footprint texture set ready: diffuse '{}'", diffuse ? diffuse : "<null>");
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

	void Install()
	{
		if (!CreateTextureSet()) {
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

	void PlaceTestPrint()
	{
		SKSE::GetTaskInterface()->AddTask([] { HandleStep(kRight, true); });
	}

	Stats GetStats()
	{
		return { g_steps.load(), g_placed.load(), g_skipped.load(), g_lastMaterial.load() };
	}
}
