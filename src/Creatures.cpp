#include "Creatures.h"

#include <mutex>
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

		// Races that share a skeleton with a different-sized animal, told apart by editor ID.
		constexpr Profile kFox{ "\\canine\\", kPaw, 0.4f, { "Canine_LFrontLegToe", "Canine_RFrontLegToe" }, kFront, kNone, true };
		constexpr Profile kElk{ "\\deer\\", kClovenHoof, 1.0f, { "ElkLFrontHoof", "ElkRFrontHoof" }, kFront, kFull, true };
		struct Override
		{
			const char*    editorID;  // lowercase fragment of the race's editor ID
			const Profile* profile;
		};
		constexpr Override kOverrides[]{ { "fox", &kFox }, { "elk", &kElk } };

		std::string Lower(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		const Profile* Lookup(RE::TESRace* a_race, RE::SEX a_sex)
		{
			const auto& model = a_race->skeletonModels[a_sex == RE::SEX::kFemale ? 1 : 0];
			const auto  path = Lower(model.GetModel() ? model.GetModel() : "");
			const Profile* found = nullptr;
			for (const auto& profile : kProfiles) {
				if (path.find(profile.skeleton) != std::string::npos) {
					found = &profile;
					break;
				}
			}
			// The race's own stored editor ID, not the virtual GetFormEditorID(): other plugins hook that, and this runs
			// on an animation thread.
			const std::string_view rawEditorID = a_race->formEditorID.empty() ? ""sv : std::string_view(a_race->formEditorID.c_str());
			const auto             editorID = Lower(rawEditorID);
			if (editorID.find("skeleton") != std::string::npos || editorID.find("soulcairnkeeper") != std::string::npos) {
				found = nullptr;  // skeleton enemies share the draugr skeleton: no fleshy prints for bare bones
			}
			if (found) {
				for (const auto& over : kOverrides) {
					if (std::string_view(over.profile->skeleton) == found->skeleton && editorID.find(over.editorID) != std::string::npos) {
						found = over.profile;
					}
				}
			}
			static const auto npcKeyword = RE::TESForm::LookupByID<RE::BGSKeyword>(0x00013794);  // ActorTypeNPC
			if (!found && npcKeyword && a_race->HasKeyword(npcKeyword)) {
				found = &kHuman;  // a humanoid race on its own skeleton: assume human bone names (skipped if missing)
			}
			logger::info("Race {:08X} '{}' ({}): {}", a_race->GetFormID(), rawEditorID, path,
				found ? found->skeleton : "no prints");
			return found;
		}

		std::mutex                                                   g_lock;
		std::unordered_map<std::uint64_t, const Profile*>           g_cache;  // (race form ID, sex) -> profile
	}

	const Profile* Find(RE::Actor* a_actor)
	{
		const auto race = a_actor->GetRace();
		const auto base = a_actor->GetActorBase();
		if (!race) {
			return nullptr;
		}
		const auto sex = base ? base->GetSex() : RE::SEX::kMale;
		const auto key = (static_cast<std::uint64_t>(race->GetFormID()) << 1) | (sex == RE::SEX::kFemale ? 1 : 0);
		std::scoped_lock lock(g_lock);
		const auto [it, added] = g_cache.try_emplace(key, nullptr);
		if (added) {
			it->second = Lookup(race, sex);
		}
		return it->second;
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

	const Profile& Humanoid()
	{
		return kHuman;
	}
}
