#include "Particles.h"

#include "Footprints.h"

#include <chrono>
#include <random>

namespace Particles
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		constexpr int   kStateCount = static_cast<int>(std::size(PuffData::kStates));
		constexpr int   kSurfaceCount = static_cast<int>(Settings::kPuffSurfaceCount);
		constexpr int   kWalk = 0, kRun = 1, kSprint = 2;
		constexpr float kPickLength = 96.0f;  // game units below the foot bone to search for ground

		// One snow and one ash impact (particles only), and a set mapping snow and ash materials to them.
		std::array<RE::BGSImpactData*, kSurfaceCount> g_impacts{};
		RE::BGSImpactDataSet*                         g_set{ nullptr };

		// Expiry of each puff alive (main thread), the player's and all NPCs' apart.
		struct Budget
		{
			std::vector<Clock::time_point> live;
			std::atomic<int>               alive{ 0 };
			int                            max;
		};
		Budget g_player{ .max = kMaxAlive };
		Budget g_npcs{ .max = kMaxAliveNpc };
		std::atomic<float>                g_lastSpeed{ 0.0f };
		std::atomic<int>                  g_lastState{ -1 };
		std::array<std::atomic<float>, 3> g_stateSpeeds{};   // learned from the actor's own walk/run/sprint flags
		std::mt19937                      g_rng{ std::random_device{}() };

		// ---- model files ------------------------------------------------------------------------------------------
		// Baked by tools/make_puff.py: kCopies files per surface and state (low and high particle count and opacity).
		// The engine keeps the path pointers we pass, so they live for the whole session.

		const std::string& ModelPath(int a_surface, int a_state, int a_copy)
		{
			static const auto paths = [] {
				std::vector<std::string> all;
				for (const auto surface : PuffData::kSurfaces) {
					for (const auto& state : PuffData::kStates) {
						for (int c = 0; c < PuffData::kCopies; ++c) {
							all.push_back(std::format("SimpleFootprints\\puffs\\{}_{}_{}.nif", surface, state.name, c));
						}
					}
				}
				return all;
			}();
			return paths[(a_surface * kStateCount + a_state) * PuffData::kCopies + a_copy];
		}

		// ---- movement ---------------------------------------------------------------------------------------------

		float HorizontalSpeed(RE::Actor* a_actor)
		{
			RE::NiPoint3 velocity;
			a_actor->GetLinearVelocity(velocity);
			return std::hypot(velocity.x, velocity.y);
		}

		// Walk, run or sprint for this step, or -1 for no puff (sneaking). The actor's own walk/run/sprint flag teaches
		// the typical speed of each state; the puff itself follows the real speed between those, picking the faster
		// state with a probability that rises with speed, so speeding up or slowing down blends over a few steps.
		int PickState(RE::Actor* a_actor, bool a_flagSpeed)
		{
			const auto state = a_actor->AsActorState();
			if (!state || state->IsSneaking()) {
				return -1;
			}
			const bool  player = a_actor->IsPlayerRef();
			const float speed = HorizontalSpeed(a_actor);
			const int   flagged = state->IsSprinting() ? kSprint : (state->IsWalking() ? kWalk : kRun);
			if (a_flagSpeed) {
				return flagged;
			}
			if (player) {
				g_lastSpeed = speed;
			}
			if (player && speed > 20.0f) {  // only the player teaches; NPCs move at near the same speeds
				auto& learned = g_stateSpeeds[flagged];
				learned = learned * 0.85f + speed * 0.15f;
			}
			const float w = g_stateSpeeds[kWalk], r = g_stateSpeeds[kRun], s = g_stateSpeeds[kSprint];
			if (!(w + 20.0f < r && r + 20.0f < s)) {
				return flagged;  // speeds not told apart (yet): trust the flag
			}
			std::uniform_real_distribution<float> roll(0.0f, 1.0f);
			if (speed <= w) {
				return kWalk;
			}
			if (speed < r) {
				return roll(g_rng) < (speed - w) / (r - w) ? kRun : kWalk;
			}
			if (speed < s) {
				return roll(g_rng) < (speed - r) / (s - r) ? kSprint : kRun;
			}
			return kSprint;
		}

		// ---- playing ----------------------------------------------------------------------------------------------

		int PruneAndCountAlive(Budget& a_budget)
		{
			const auto now = Clock::now();
			std::erase_if(a_budget.live, [&](const Clock::time_point& a_expires) { return a_expires <= now; });
			a_budget.alive = static_cast<int>(a_budget.live.size());
			return a_budget.alive;
		}

		bool Play(RE::Actor* a_actor, const char* a_footNode, int a_state, bool a_small)
		{
			auto& budget = a_actor->IsPlayerRef() ? g_player : g_npcs;
			if (!g_set || g_set->impactMap.empty() || PruneAndCountAlive(budget) >= budget.max) {
				return false;
			}
			// Copies differ in particle count and opacity (0 = low end); a random one per step avoids a big/small rhythm.
			// Bare feet and medium creatures kick up less: always the low end.
			const int   copy = a_small ? 0 : std::uniform_int_distribution<int>(0, PuffData::kCopies - 1)(g_rng);
			const float duration = PuffData::kStates[a_state].maxLife + 0.5f;
			for (int s = 0; s < kSurfaceCount; ++s) {
				g_impacts[s]->SetModel(ModelPath(s, a_state, copy).c_str());
				g_impacts[s]->data.effectDuration = duration;
			}
			// Straight down, leaning half a unit backwards (as tuned).
			const float  heading = a_actor->GetAngleZ();
			RE::NiPoint3 direction{ -0.5f * std::sin(heading), -0.5f * std::cos(heading), -1.0f };
			direction.Unitize();
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			const bool played = impacts && impacts->PlayImpactEffect(a_actor, g_set, a_footNode, direction, kPickLength, false, false);
			if (played) {
				budget.live.push_back(Clock::now() + std::chrono::milliseconds(static_cast<int>(duration * 1000.0f)));
				budget.alive = static_cast<int>(budget.live.size());
			}
			return played;
		}

		// The vanilla impact that plays ImpactArrowWood.nif: its placement settings are the base for ours.
		RE::BGSImpactData* FindVanillaDustImpact()
		{
			for (const auto impact : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSImpactData>()) {
				std::string model = impact && impact->GetModel() ? impact->GetModel() : "";
				std::ranges::transform(model, model.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (model.find("impactarrowwood") != std::string::npos) {
					return impact;
				}
			}
			return nullptr;
		}

		template <class T>
		T* NewForm()
		{
			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<T>();
			return factory ? factory->Create() : nullptr;
		}

		void FillSet()
		{
			if (!g_set) {
				return;
			}
			g_set->impactMap.clear();
			for (const auto type : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSMaterialType>()) {
				const auto surface = type ? Footprints::Classify(type->materialID) : std::nullopt;
				const int  index = surface == Settings::Surface::Snow ? 0 : (surface == Settings::Surface::Ash ? 1 : -1);
				if (index >= 0 && Settings::puffOn[index]) {
					g_set->impactMap.insert_or_assign(type, g_impacts[index]);
				}
			}
			logger::info("Puff surfaces: {} material types mapped", g_set->impactMap.size());
		}
	}

	void Install()
	{
		g_stateSpeeds[kWalk] = 90.0f;  // starting guesses; replaced by what the player actually does
		g_stateSpeeds[kRun] = 300.0f;
		g_stateSpeeds[kSprint] = 450.0f;

		const auto vanilla = FindVanillaDustImpact();
		if (!vanilla) {
			logger::error("No vanilla ImpactArrowWood impact found; puffs disabled");
			return;
		}
		g_set = NewForm<RE::BGSImpactDataSet>();
		for (auto& impact : g_impacts) {
			impact = NewForm<RE::BGSImpactData>();
			if (!impact || !g_set) {
				logger::error("Could not create the puff impact forms; puffs disabled");
				g_set = nullptr;
				return;
			}
			impact->data = vanilla->data;
			impact->data.orient = RE::BGSImpactData::ORIENTATION::kSurfaceNormal;
			impact->data.soundLevel = RE::SOUND_LEVEL::kSilent;
			impact->data.flags.set(RE::BGSImpactData::IMPACT_DATA_DATA::Flag::kNoDecalData);  // particles only
			impact->dData = vanilla->dData;
			impact->decalTextureSet = nullptr;
			impact->decalTextureSet2 = nullptr;
			impact->sound1 = nullptr;
			impact->sound2 = nullptr;
			impact->hazard = nullptr;
		}
		FillSet();
		logger::info("Puffs ready");
	}

	void RefreshSurfaces()
	{
		SKSE::GetTaskInterface()->AddUITask([] { FillSet(); });
	}

	void OnStep(RE::Actor* a_actor, const char* a_footNode, bool a_small, bool a_flagSpeed)
	{
		const int state = PickState(a_actor, a_flagSpeed);
		if (a_actor->IsPlayerRef()) {
			g_lastState = state;
		}
		if (state >= 0) {
			const bool played = Play(a_actor, a_footNode, state, a_small);
			logger::debug("  puff {} -> {}", PuffData::kStates[state].name, played ? "played" : "none");
		}
	}

	void OnLanding(RE::Actor* a_actor, const char* const (&a_footNodes)[2])
	{
		if (!Settings::landingPuff) {
			return;
		}
		const bool barefoot = !a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kFeet);
		for (const auto node : a_footNodes) {
			Play(a_actor, node, kSprint, barefoot);
		}
	}

	Stats GetStats()
	{
		return { g_player.alive.load(), g_npcs.alive.load(), g_lastSpeed.load(), { g_stateSpeeds[0].load(), g_stateSpeeds[1].load(), g_stateSpeeds[2].load() },
			g_lastState.load() };
	}
}
