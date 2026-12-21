#include "Footprints.h"

#include <chrono>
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

		// Relative to Data\Textures\ (prefixed with "textures\" if vanilla texture sets store it that way).
		constexpr auto kDiffuse = "SimpleFootprints\\placeholder.dds";
		constexpr auto kNormal = "SimpleFootprints\\placeholder_n.dds";

		RE::BGSTextureSet* g_textureSet = nullptr;

		std::atomic<std::uint32_t>   g_steps{ 0 };
		std::atomic<std::uint32_t>   g_placed{ 0 };
		std::atomic<std::uint32_t>   g_skipped{ 0 };
		std::atomic<RE::MATERIAL_ID> g_lastMaterial{ RE::MATERIAL_ID::kNone };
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

		void PlaceFootprint(Foot a_foot)
		{
			const auto player = RE::PlayerCharacter::GetSingleton();
			const auto cell = player ? player->GetParentCell() : nullptr;
			const auto tes = RE::TES::GetSingleton();
			const auto decals = RE::BGSDecalManager::GetSingleton();
			if (!cell || !tes || !decals || !g_textureSet) {
				return;
			}

			const auto footName = a_foot == kLeft ? "L" : "R";
			const auto foot = FootPosition(player, a_foot);

			// Cast a short ray down through the foot to find the exact ground point and the object under it.
			const RE::NiPoint3 from = foot + RE::NiPoint3{ 0.0f, 0.0f, 30.0f };
			const RE::NiPoint3 to = foot - RE::NiPoint3{ 0.0f, 0.0f, 60.0f };
			const float        scale = RE::bhkWorld::GetWorldScale();

			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(from * scale);
			pick.rayInput.to = RE::hkVector4(to * scale);
			RE::CFilter filter{};
			player->GetCollisionFilterInfo(filter);
			filter.SetCollisionLayer(RE::COL_LAYER::kLOS);  // keeps the player's group, so the ray ignores the player
			pick.rayInput.filterInfo = filter;

			const auto hitObject = tes->Pick(pick);
			if (!hitObject || !pick.rayOutput.HasHit()) {
				logger::debug("  [{}] no ground hit below foot ({:.0f},{:.0f},{:.0f})", footName, foot.x, foot.y, foot.z);
				return;
			}

			const RE::NiPoint3 hit = from + (to - from) * pick.rayOutput.hitFraction;
			RE::NiPoint3       normal = ToNi(pick.rayOutput.normal);
			if (normal.SqrLength() < 0.01f) {
				normal = { 0.0f, 0.0f, 1.0f };
			}
			const auto hitRef = hitObject->GetUserData();

			RE::DECAL_CREATION_DATA data{};
			data.origin = hit;
			data.direction = normal;
			data.surfaceNormal = normal;
			if (hitRef) {
				data.objRef = hitRef->GetHandle();
			}
			data.avObj = RE::NiPointer<RE::NiAVObject>(hitObject);
			data.texSet = g_textureSet;
			data.width = Settings::size;
			data.height = Settings::size;
			data.depth = 16.0f;
			data.rotation.SetEulerAnglesXYZ(0.0f, 0.0f, player->GetAngleZ());
			data.parentCell = cell;
			data.angleThreshold = 60.0f;
			data.unkBB = 1;  // skip the decal-LOD distance gate: prints are always near the player

			const auto before = decals->decalCount;
			const auto beforeArr = decals->decals.size() + decals->simpleDecals.size();
			decals->ApplyDecal(data, true);
			const bool placed = decals->decalCount != before || decals->decals.size() + decals->simpleDecals.size() != beforeArr;
			if (placed) {
				++g_placed;
			}
			logger::debug("  [{}] hit '{}' ref {:08X} at ({:.0f},{:.0f},{:.0f}) normal ({:.2f},{:.2f},{:.2f}) -> decal {} (count {} -> {})",
				footName, hitObject->name.c_str(), hitRef ? hitRef->GetFormID() : 0, hit.x, hit.y, hit.z,
				normal.x, normal.y, normal.z, placed ? "PLACED" : "not placed", before, decals->decalCount);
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
				const auto             controller = actor->GetCharController();
				const auto             material = controller ? controller->surfaceMaterial : RE::MATERIAL_ID::kNone;
				g_lastMaterial = material;

				const auto foot = FootFromTag(tag);
				const auto surface = Classify(material);
				const bool wanted = foot && surface && Settings::IsOn(*surface);
				logger::debug("Step '{}' foot={} material={} -> {}", tag, foot ? (*foot == kLeft ? "L" : "R") : "?",
					RE::MaterialIDToString(material), wanted ? "footprint" : (surface ? "surface off" : "hard/none, skip"));
				if (!wanted) {
					++g_skipped;
					return RE::BSEventNotifyControl::kContinue;
				}

				const double now = NowSeconds();
				auto&        last = g_lastStepTime[*foot];
				if (now - last.load() < Settings::minStepInterval) {
					logger::debug("  throttled (same foot within {:.2f}s)", Settings::minStepInterval.load());
					return RE::BSEventNotifyControl::kContinue;
				}
				last = now;

				// Footstep events can come from animation worker threads; raycast and decal on the main thread.
				SKSE::GetTaskInterface()->AddTask([f = *foot] { PlaceFootprint(f); });
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// Matches vanilla's convention for decal texture paths by looking at an existing decal texture set.
		std::string ResolvePath(const char* a_relative)
		{
			if (const auto dh = RE::TESDataHandler::GetSingleton()) {
				for (const auto set : dh->GetFormArray<RE::BGSTextureSet>()) {
					if (!set || !set->decalData) {
						continue;
					}
					const auto vanilla = set->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
					if (vanilla && *vanilla) {
						const bool prefixed = std::string_view(vanilla).size() >= 9 &&
						                      _strnicmp(vanilla, "textures\\", 9) == 0;
						static bool logged = false;
						if (!logged) {
							logger::info("Vanilla decal texture path example ({:08X}): '{}'", set->GetFormID(), vanilla);
							logged = true;
						}
						return prefixed ? "textures\\"s + a_relative : std::string(a_relative);
					}
				}
			}
			return a_relative;
		}

		bool CreateTextureSet()
		{
			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::BGSTextureSet>();
			g_textureSet = factory ? factory->Create() : nullptr;
			if (!g_textureSet) {
				logger::error("Could not create the footprint texture set");
				return false;
			}
			g_textureSet->SetTexturePath(RE::BSTextureSet::Texture::kDiffuse, ResolvePath(kDiffuse).c_str());
			g_textureSet->SetTexturePath(RE::BSTextureSet::Texture::kNormal, ResolvePath(kNormal).c_str());
			const auto diffuse = g_textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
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

	Stats GetStats()
	{
		return { g_steps.load(), g_placed.load(), g_skipped.load(), g_lastMaterial.load() };
	}
}
