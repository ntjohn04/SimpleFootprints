#include "Particles.h"

#include "Footprints.h"

#include <map>

namespace Particles
{
	namespace
	{
		std::vector<Candidate> g_candidates;

		// Ground point below the foot: landscape height in exteriors, otherwise a typical ankle height below.
		RE::NiPoint3 GroundBelow(RE::Actor* a_actor, const RE::NiPoint3& a_foot)
		{
			RE::NiPoint3 pos = a_foot;
			const auto   cell = a_actor->GetParentCell();
			const auto   tes = RE::TES::GetSingleton();
			float        z = 0.0f;
			if (cell && !cell->IsInteriorCell() && tes && tes->GetLandHeight(a_foot, z) && std::abs(a_foot.z - z) < 60.0f) {
				pos.z = z;
			} else {
				pos.z -= 8.0f;
			}
			return pos;
		}

		void Spawn(RE::Actor* a_actor, const RE::NiPoint3& a_foot, const char* a_reason)
		{
			const int index = selected;
			const auto cell = a_actor->GetParentCell();
			if (!cell || index < 0 || index >= static_cast<int>(g_candidates.size())) {
				return;
			}
			const auto&   candidate = g_candidates[index];
			const auto    pos = GroundBelow(a_actor, a_foot);
			RE::NiMatrix3 upright{};  // identity: effect's own up axis stays up
			const auto    effect = cell->PlaceParticleEffect(lifetime, candidate.model.c_str(), upright, pos, scale, 0, nullptr);
			logger::debug("  particle #{} '{}' scale {:.2f} lifetime {:.1f}s ({}) -> {}", index, candidate.model, scale.load(),
				lifetime.load(), a_reason, effect ? "spawned" : "FAILED");
		}
	}

	void Discover()
	{
		const auto dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			return;
		}

		std::map<std::string, Candidate> byModel;
		std::size_t                      sets = 0;
		for (const auto set : dh->GetFormArray<RE::BGSImpactDataSet>()) {
			if (!set) {
				continue;
			}
			++sets;
			for (const auto& [type, impact] : set->impactMap) {
				if (!type || !impact || !Footprints::Classify(type->materialID)) {
					continue;
				}
				const std::string model = impact->model.c_str();
				if (model.empty()) {
					continue;
				}
				auto& candidate = byModel[model];
				candidate.model = model;
				++candidate.uses;
				if (std::ranges::find(candidate.materials, type->materialID) == candidate.materials.end()) {
					candidate.materials.push_back(type->materialID);
				}
			}
		}

		g_candidates.clear();
		for (auto& [model, candidate] : byModel) {
			g_candidates.push_back(std::move(candidate));
		}
		std::ranges::sort(g_candidates, [](const Candidate& a, const Candidate& b) { return a.uses > b.uses; });

		logger::info("Particle discovery: {} impact data sets scanned, {} particle models used on soft ground", sets, g_candidates.size());
		for (std::size_t i = 0; i < g_candidates.size(); ++i) {
			auto& c = g_candidates[i];
			std::string materials;
			for (const auto m : c.materials) {
				materials += materials.empty() ? "" : ", ";
				materials += RE::MaterialIDToString(m);
			}
			c.label = std::format("#{} {} [{}]", i, c.model, materials);
			logger::info("  #{:<3} uses {:<3} [{}] {}", i, c.uses, materials, c.model);
		}
	}

	const std::vector<Candidate>& Candidates()
	{
		return g_candidates;
	}

	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, RE::MATERIAL_ID)
	{
		if (everyStep) {
			Spawn(a_actor, a_foot, "step");
		}
	}

	void PlaySelectedUnderPlayer()
	{
		SKSE::GetTaskInterface()->AddUITask([] {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->Get3D(false)) {
				return;
			}
			RE::NiPoint3 foot = player->GetPosition();
			static const RE::BSFixedString kRightFoot{ "NPC R Foot [Rft ]"sv };
			if (const auto node = player->Get3D(false)->GetObjectByName(kRightFoot)) {
				foot = node->world.translate;
			}
			Spawn(player, foot, "button");
		});
	}
}
