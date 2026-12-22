#include "Creatures.h"

#include <unordered_map>

namespace Creatures
{
	namespace
	{
		using enum Shape;
		using enum Tags;
		using enum Puff;

		constexpr const char* kHumanFeet[2]{ "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" };

		constexpr Profile kHuman{ "\\character\\", kHumanoid, 1.0f, { kHumanFeet[0], kHumanFeet[1] }, kLeftRight, kFull, false };

		// Bone names and tags read from the vanilla skeletons and behaviour files. First match wins. Sizes: the player's
		// footprint length is 1; vanilla race heights are 1 (wolves and foxes 1.2, deer and elk 0.85) and nearly every
		// creature has scale 1.
		constexpr Profile kProfiles[]{
			kHuman,
			{ "\\draugr\\character assets\\skeleton.nif", kHumanoid, 1.0f, { "NPC L Foot [LLft ]", "NPC R Foot [Rft ]" }, kLeftRight, kFull, false },
			{ "\\falmer\\", kHumanoid, 1.0f, { "NPC L Foot", "NPC R Foot" }, kLeftRight, kFull, false },
			{ "\\boarriekling\\", kClovenHoof, 0.65f, { "Boar_LFrontLegHoof_1", "Boar_RFrontLeg_Hoof_1" }, kFront, kSmall, true },
			{ "\\riekling\\", kHumanoid, 0.7f, { "NPC L Foot", "NPC R Foot" }, kLeftRight, kSmall, false },
			{ "\\troll\\", kTrollFoot, 1.35f, { kHumanFeet[0], kHumanFeet[1] }, kAny, kFull, true },
			{ "\\horse\\", kHorseHoof, 0.85f, { "HorseLFrontHoof", "HorseFrontRLegFrontHoof" }, kFront, kFull, true },
			{ "\\deer\\", kClovenHoof, 0.75f, { "ElkLFrontHoof", "ElkRFrontHoof" }, kFront, kFull, true },
			{ "\\cow\\", kClovenHoof, 0.85f, { "L_FrontHoof", "R_FrontHoof" }, kFront, kFull, true },
			{ "\\goat\\", kClovenHoof, 0.55f, { "Goat_LFrontLegToe", "Goat_RFrontLegToe" }, kFront, kSmall, true },
			{ "\\canine\\", kPaw, 0.55f, { "Canine_LFrontLegToe", "Canine_RFrontLegToe" }, kFront, kSmall, true },
			{ "\\bear\\", kPaw, 1.1f, { "NPC LArmPalm", "NPC RArmPalm" }, kFront, kFull, true },
			{ "\\sabrecat\\", kPaw, 0.9f, { "Sabrecat_LeftHand[LHnd]", "Sabrecat_RightHand[RHnd]" }, kFront, kFull, true },
			{ "\\skeever\\", kPaw, 0.35f, { "LArm_Palm", "RArm_Palm" }, kFront, kNone, true },
			{ "\\hagraven\\", kBirdClaw, 0.8f, { "NPC L Foot [Lft ]", "NPC R Foot [Lft ]" }, kLeftRight, kSmall, false },
		};

		// Vanilla races that need something other than their skeleton's profile, by plugin and form ID. A plugin that
		// isn't installed is simply skipped.
		struct RaceID
		{
			RE::FormID       id;
			std::string_view plugin;
		};

		// Share a skeleton with a different-sized animal.
		constexpr Profile kFox{ "\\canine\\", kPaw, 0.4f, { "Canine_LFrontLegToe", "Canine_RFrontLegToe" }, kFront, kNone, true };
		constexpr Profile kElk{ "\\deer\\", kClovenHoof, 1.0f, { "ElkLFrontHoof", "ElkRFrontHoof" }, kFront, kFull, true };
		constexpr std::pair<RaceID, const Profile*> kRaceProfiles[]{
			{ { 0x109C7C, "Skyrim.esm"sv }, &kFox },  // FoxRace
			{ { 0x0131ED, "Skyrim.esm"sv }, &kElk },  // ElkRace
		};

		// Skeleton enemies on the draugr skeleton: no (fleshy) prints for bare bones.
		constexpr RaceID kNoPrints[]{
			{ 0x0EB872, "Skyrim.esm"sv },      // SkeletonNecroRace
			{ 0x0B9FD7, "Skyrim.esm"sv },      // RigidSkeletonRace
			{ 0x0023E2, "Dawnguard.esm"sv },   // SkeletonArmorRace
			{ 0x00894D, "Dawnguard.esm"sv },   // DLC1SoulCairnSkeletonArmorRace
			{ 0x007AF3, "Dawnguard.esm"sv },   // DLC1SoulCairnKeeperRace
			{ 0x006AFA, "Dawnguard.esm"sv },   // DLC1SoulCairnSkeletonNecroRace
			{ 0x03CECB, "Dragonborn.esm"sv },  // DLC2RigidSkeletonRace
		};

		constexpr RaceID kActorTypeNPC{ 0x013794, "Skyrim.esm"sv };  // keyword

		std::string Lower(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		// The profile for a skeleton path (first match), or nullptr.
		const Profile* BySkeleton(const RE::TESModel& a_skeleton)
		{
			const auto path = Lower(a_skeleton.GetModel() ? a_skeleton.GetModel() : "");
			for (const auto& profile : kProfiles) {
				if (path.find(profile.skeleton) != std::string::npos) {
					return &profile;
				}
			}
			return nullptr;
		}

		// Built once at kDataLoaded, read-only afterwards (footstep events read it from animation threads).
		std::unordered_map<const RE::TESRace*, std::array<const Profile*, 2>> g_races;  // [male, female]
	}

	void Install()
	{
		const auto dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			return;
		}
		const auto npcKeyword = dh->LookupForm<RE::BGSKeyword>(kActorTypeNPC.id, kActorTypeNPC.plugin);
		for (const auto race : dh->GetFormArray<RE::TESRace>()) {
			if (!race) {
				continue;
			}
			std::array<const Profile*, 2> profiles{};
			for (std::size_t sex = 0; sex < 2; ++sex) {
				profiles[sex] = BySkeleton(race->skeletonModels[sex]);
				if (!profiles[sex] && npcKeyword && race->HasKeyword(npcKeyword)) {
					profiles[sex] = &kHuman;  // a humanoid race on its own skeleton: human bone names (skipped if missing)
				}
			}
			if (profiles[0] || profiles[1]) {
				g_races.emplace(race, profiles);
			}
		}
		for (const auto& [id, profile] : kRaceProfiles) {
			if (const auto race = dh->LookupForm<RE::TESRace>(id.id, id.plugin)) {
				g_races.insert_or_assign(race, std::array{ profile, profile });
			}
		}
		for (const auto& id : kNoPrints) {
			if (const auto race = dh->LookupForm<RE::TESRace>(id.id, id.plugin)) {
				g_races.erase(race);
			}
		}
		logger::info("Creature prints: {} races", g_races.size());
		for (const auto& [race, profiles] : g_races) {
			const auto profile = profiles[0] ? profiles[0] : profiles[1];
			logger::debug("  {:08X} {} -> {}", race->GetFormID(), race->GetFormEditorID(), profile->skeleton);
		}
	}

	const Profile* Find(RE::Actor* a_actor)
	{
		const auto race = a_actor->GetRace();
		const auto it = race ? g_races.find(race) : g_races.end();
		if (it == g_races.end()) {
			return nullptr;
		}
		const auto base = a_actor->GetActorBase();
		return it->second[base && base->GetSex() == RE::SEX::kFemale ? 1 : 0];
	}

	float SizeOf(RE::Actor* a_actor, const Profile& a_profile)
	{
		float height = 1.0f;
		if (const auto race = a_actor->GetRace()) {
			const auto base = a_actor->GetActorBase();
			const auto h = race->data.height[base && base->GetSex() == RE::SEX::kFemale ? 1 : 0];
			height = h > 0.05f ? h : 1.0f;
		}
		const float scale = a_actor->GetScale();
		return a_profile.size * height * (scale > 0.05f ? scale : 1.0f);
	}
}
