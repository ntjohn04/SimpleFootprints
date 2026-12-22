#include "Particles.h"

#include "Footprints.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <numbers>
#include <random>

namespace Particles
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		constexpr int   kStateCount = static_cast<int>(std::size(PuffData::kStates));
		constexpr int   kSurfaceCount = static_cast<int>(Settings::kPuffSurfaceCount);
		constexpr int   kWalk = 0, kRun = 1, kSprint = 2;
		constexpr float kEmitDuration = 1.0f / 15.0f;  // the vanilla emitter is switched on for this long per puff
		constexpr float kPickLength = 96.0f;           // game units below the foot bone to search for ground
		constexpr auto  kRawModel = "Data/Meshes/SimpleFootprints/puff_raw.nif";

		// One snow and one ash impact (particles only), and a set mapping snow and ash materials to them.
		std::array<RE::BGSImpactData*, kSurfaceCount> g_impacts{};
		RE::BGSImpactDataSet*                         g_set{ nullptr };

		int                               g_generation = 0;  // file set in use (main thread)
		std::array<int, kStateCount>      g_nextCopy{};
		std::vector<Clock::time_point>    g_live;            // expiry of each puff alive (main thread)
		std::atomic<int>                  g_alive{ 0 };
		std::atomic<bool>                 g_lookQueued{ false };
		std::atomic<float>                g_lastSpeed{ 0.0f };
		std::atomic<int>                  g_lastState{ -1 };
		std::array<std::atomic<float>, 3> g_stateSpeeds{};   // learned from the actor's own walk/run/sprint flags
		std::mt19937                      g_rng{ std::random_device{}() };

		// ---- model files ------------------------------------------------------------------------------------------
		// The engine runs one puff per model file at a time, only finds files that existed when it started, and caches
		// loaded models. So every surface and state has kCopies files, in kGenerations sets: the plugin rewrites a
		// spare set (never new names) when the colour changes. The engine keeps the path pointers we pass.

		const std::string& ModelPath(int a_generation, int a_surface, int a_state, int a_copy)
		{
			static const auto paths = [] {
				std::vector<std::string> all;
				for (int g = 0; g < PuffData::kGenerations; ++g) {
					for (const auto& surface : PuffData::kSurfaces) {
						for (const auto& state : PuffData::kStates) {
							for (int c = 0; c < PuffData::kCopies; ++c) {
								all.push_back(std::format("SimpleFootprints\\puffs\\g{}\\{}_{}_{:02}.nif", g, surface.name, state.name, c));
							}
						}
					}
				}
				return all;
			}();
			return paths[((a_generation * kSurfaceCount + a_surface) * kStateCount + a_state) * PuffData::kCopies + a_copy];
		}

		std::string FilePath(const std::string& a_modelPath) { return "Data/Meshes/" + a_modelPath; }

		const std::vector<char>& Raw()
		{
			static const auto raw = [] {
				std::ifstream     in(kRawModel, std::ios::binary);
				std::vector<char> bytes{ std::istreambuf_iterator<char>(in), {} };
				if (bytes.size() != PuffData::kFileSize) {
					logger::error("Puff model '{}' is {} bytes, expected {}", kRawModel, bytes.size(), PuffData::kFileSize);
					bytes.clear();
				}
				return bytes;
			}();
			return raw;
		}

		struct Look
		{
			std::array<std::array<int, 3>, kSurfaceCount> color;
			float                                         strength;
		};

		Look CurrentLook()
		{
			Look look{};
			for (int s = 0; s < kSurfaceCount; ++s) {
				for (int c = 0; c < 3; ++c) {
					look.color[s][c] = Settings::puffColor[s][c];
				}
			}
			look.strength = Settings::puffStrength;
			return look;
		}

		void Put(std::vector<char>& a_bytes, std::size_t a_offset, std::initializer_list<float> a_values)
		{
			for (const float v : a_values) {
				std::memcpy(a_bytes.data() + a_offset, &v, sizeof(float));
				a_offset += sizeof(float);
			}
		}

		// Mirrors tools/make_puff.py patch() operation by operation (float32), so default settings reproduce the
		// shipped files exactly and nothing is written.
		float Rad(float a_degrees) { return a_degrees * std::numbers::pi_v<float> / 180.0f; }
		float Mid(const float (&a_range)[2]) { return 0.5f * (a_range[0] + a_range[1]); }
		float Half(const float (&a_range)[2]) { return 0.5f * (a_range[1] - a_range[0]); }

		std::vector<char> Patched(int a_surface, int a_state, int a_copy, const Look& a_look)
		{
			const auto& s = PuffData::kStates[a_state];
			auto        bytes = Raw();
			Put(bytes, PuffData::kEmitter, { Mid(s.speed), Half(s.speed), Rad(90.0f - Mid(s.up)), Rad(Half(s.up)), 0.0f, Rad(s.spread) });
			Put(bytes, PuffData::kEmitter + 40, { Mid(s.size), Half(s.size), Mid(s.life), Half(s.life) });

			// Count and opacity per copy: two fixed permutations spread them evenly over their ranges.
			const float tc = static_cast<float>((a_copy * 7) % PuffData::kCopies) / static_cast<float>(PuffData::kCopies - 1);
			const float to = static_cast<float>((a_copy * 13) % PuffData::kCopies) / static_cast<float>(PuffData::kCopies - 1);
			const int   count = static_cast<int>(std::floor(static_cast<float>(s.count[0]) + tc * static_cast<float>(s.count[1] - s.count[0]) + 0.5f));
			const float opacity = std::min((s.opacity[0] + to * (s.opacity[1] - s.opacity[0])) * a_look.strength, 1.0f);

			float c[3];
			for (int i = 0; i < 3; ++i) {
				c[i] = static_cast<float>(a_look.color[a_surface][i]) / 255.0f;
			}
			// Colour 2 (full opacity) until kHold of the life, then fading to colour 3 (transparent) at death.
			Put(bytes, PuffData::kColorModifier + 8, { 0.0f, 0.0f, PuffData::kHold, 1.0f });
			Put(bytes, PuffData::kColorModifier + 24, {
				c[0], c[1], c[2], 0.0f,
				c[0], c[1], c[2], opacity,
				std::min(c[0] * 1.08f, 1.0f), std::min(c[1] * 1.08f, 1.0f), std::min(c[2] * 1.08f, 1.0f), 0.0f,
			});
			Put(bytes, PuffData::kBirthRate, { (static_cast<float>(count) + 0.5f) / kEmitDuration });

			// Lit like vanilla outdoor ambient effects (blowing snow, fog): Effect Lighting + External Emittance.
			std::uint32_t flags[2];
			std::memcpy(flags, bytes.data() + PuffData::kShaderFlags, sizeof(flags));
			flags[0] |= 1u << 29;
			flags[1] |= 1u << 30;
			std::memcpy(bytes.data() + PuffData::kShaderFlags, flags, sizeof(flags));
			bytes[PuffData::kLightingInfluence] = static_cast<char>(255);
			return bytes;
		}

		// Writes a_look into file set a_generation; files that already match are left alone. Returns files written.
		int WriteGeneration(int a_generation, const Look& a_look)
		{
			if (Raw().empty()) {
				return 0;
			}
			int written = 0;
			for (int s = 0; s < kSurfaceCount; ++s) {
				for (int st = 0; st < kStateCount; ++st) {
					for (int c = 0; c < PuffData::kCopies; ++c) {
						const auto        bytes = Patched(s, st, c, a_look);
						const auto        file = FilePath(ModelPath(a_generation, s, st, c));
						std::ifstream     in(file, std::ios::binary);
						std::vector<char> current{ std::istreambuf_iterator<char>(in), {} };
						in.close();
						if (current == bytes) {
							continue;
						}
						std::ofstream out(file, std::ios::binary | std::ios::trunc);
						out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
						if (!out) {
							logger::error("Could not write puff model {}", file);
							return written;
						}
						++written;
					}
				}
			}
			return written;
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
		int PickState(RE::Actor* a_actor)
		{
			const auto state = a_actor->AsActorState();
			if (!state || state->IsSneaking()) {
				return -1;
			}
			const float speed = HorizontalSpeed(a_actor);
			g_lastSpeed = speed;
			const int flagged = state->IsSprinting() ? kSprint : (state->IsWalking() ? kWalk : kRun);
			if (speed > 20.0f) {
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

		int PruneAndCountAlive()
		{
			const auto now = Clock::now();
			std::erase_if(g_live, [&](const Clock::time_point& a_expires) { return a_expires <= now; });
			g_alive = static_cast<int>(g_live.size());
			return g_alive;
		}

		bool Play(RE::Actor* a_actor, const char* a_footNode, int a_state)
		{
			if (!g_set || g_set->impactMap.empty() || PruneAndCountAlive() >= kMaxAlive) {
				return false;
			}
			const int   copy = g_nextCopy[a_state]++ % PuffData::kCopies;
			const float duration = PuffData::kStates[a_state].life[1] + 0.5f;
			for (int s = 0; s < kSurfaceCount; ++s) {
				g_impacts[s]->SetModel(ModelPath(g_generation, s, a_state, copy).c_str());
				g_impacts[s]->data.effectDuration = duration;
			}
			// Straight down, leaning half a unit backwards (as tuned).
			const float  heading = a_actor->GetAngleZ();
			RE::NiPoint3 direction{ -0.5f * std::sin(heading), -0.5f * std::cos(heading), -1.0f };
			direction.Unitize();
			const auto impacts = RE::BGSImpactManager::GetSingleton();
			const bool played = impacts && impacts->PlayImpactEffect(a_actor, g_set, a_footNode, direction, kPickLength, false, false);
			if (played) {
				g_live.push_back(Clock::now() + std::chrono::milliseconds(static_cast<int>(duration * 1000.0f)));
				g_alive = static_cast<int>(g_live.size());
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

		// Before any puff is loaded, so the engine has nothing cached yet: set 0 carries the current colours.
		const int written = WriteGeneration(0, CurrentLook());
		logger::info("Puffs ready ({} model files updated for the colour settings)", written);
	}

	void RefreshSurfaces()
	{
		SKSE::GetTaskInterface()->AddUITask([] { FillSet(); });
	}

	void LookChanged()
	{
		if (g_lookQueued.exchange(true)) {
			return;  // one rewrite is already waiting and will pick up this change too
		}
		SKSE::GetTaskInterface()->AddUITask([] {
			g_lookQueued = false;
			// The current set may be cached by the engine; write the next one and switch to it.
			const int next = (g_generation + 1) % PuffData::kGenerations;
			const int written = WriteGeneration(next, CurrentLook());
			g_generation = next;
			logger::info("Puff colours updated (set {}, {} files written)", next, written);
		});
	}

	void OnStep(RE::Actor* a_actor, const char* a_footNode)
	{
		const int state = PickState(a_actor);
		g_lastState = state;
		if (state >= 0) {
			const bool played = Play(a_actor, a_footNode, state);
			logger::debug("  puff {} at {:.0f} u/s -> {}", PuffData::kStates[state].name, g_lastSpeed.load(), played ? "played" : "none");
		}
	}

	void OnLanding(RE::Actor* a_actor, const char* const (&a_footNodes)[2])
	{
		if (!Settings::landingPuff) {
			return;
		}
		for (const auto node : a_footNodes) {
			Play(a_actor, node, kSprint);
		}
	}

	Stats GetStats()
	{
		return { g_alive.load(), g_lastSpeed.load(), { g_stateSpeeds[0].load(), g_stateSpeeds[1].load(), g_stateSpeeds[2].load() },
			g_lastState.load() };
	}
}
