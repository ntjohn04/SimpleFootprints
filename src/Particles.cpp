#include "Particles.h"

#include "Footprints.h"

#include <fstream>
#include <numbers>
#include <random>

namespace Particles
{
	namespace
	{
		using Surface = Settings::Surface;

		constexpr int   kCopies = 4;                // puff_<surface>_<0..3>.nif, see tools/make_puff.py
		constexpr float kEmitDuration = 1.0f / 15;  // the vanilla emitter is switched on for this long per puff
		constexpr auto  kIniPath = "Data/SKSE/Plugins/SimpleFootprints_Particles.ini";

		std::array<Profile, Settings::kSurfaceCount>                                   g_profiles{};
		std::array<std::array<RE::NiPointer<RE::NiNode>, kCopies>, Settings::kSurfaceCount> g_templates{};
		std::array<int, Settings::kSurfaceCount>                                       g_nextCopy{};
		std::vector<RE::NiPointer<RE::BSTempEffectParticle>>                           g_live;
		std::string                                                                    g_lastCheck = "no puff yet";
		std::mt19937                                                                   g_rng{ std::random_device{}() };

		float Rad(float a_degrees) { return a_degrees * std::numbers::pi_v<float> / 180.0f; }

		std::string SurfaceName(Surface a_surface)
		{
			std::string name = Settings::kSurfaceInfo[static_cast<std::size_t>(a_surface)].label;
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return name;
		}

		// The engine keeps the model-name pointer we pass to PlaceParticleEffect and loads the model later
		// (BSTempEffectParticle::modelName), so every path must live for the whole session.
		const std::string& ModelPath(Surface a_surface, int a_copy)
		{
			static const auto paths = [] {
				std::array<std::array<std::string, kCopies>, Settings::kSurfaceCount> all;
				for (std::size_t s = 0; s < Settings::kSurfaceCount; ++s) {
					for (int c = 0; c < kCopies; ++c) {
						all[s][c] = std::format("SimpleFootprints\\puff_{}_{}.nif", SurfaceName(static_cast<Surface>(s)), c);
					}
				}
				return all;
			}();
			return paths[static_cast<std::size_t>(a_surface)][a_copy];
		}

		RE::NiNode* Template(Surface a_surface, int a_copy)
		{
			auto& slot = g_templates[static_cast<std::size_t>(a_surface)][a_copy];
			if (!slot) {
				const auto& path = ModelPath(a_surface, a_copy);
				RE::BSModelDB::DBTraits::ArgsType args{};
				const auto result = RE::BSModelDB::Demand(path.c_str(), slot, args);
				logger::info("Loaded puff template '{}' -> {} (error code {})", path, slot ? "ok" : "FAILED", static_cast<int>(result));
			}
			return slot.get();
		}

		template <class F>
		void ForEachParticleSystem(RE::NiAVObject* a_object, F&& a_func)
		{
			if (!a_object) {
				return;
			}
			if (const auto system = netimmerse_cast<RE::NiParticleSystem*>(a_object)) {
				a_func(system);
			}
			if (const auto node = a_object->AsNode()) {
				for (const auto& child : node->GetChildren()) {
					ForEachParticleSystem(child.get(), a_func);
				}
			}
		}

		RE::NiPSysEmitter* FindEmitter(RE::NiParticleSystem* a_system)
		{
			for (const auto& modifier : a_system->GetParticleSystemRuntimeData().modifierList) {
				if (const auto emitter = netimmerse_cast<RE::NiPSysEmitter*>(modifier.get())) {
					return emitter;
				}
			}
			return nullptr;
		}

		// Writes a profile (and this puff's direction) into a model.
		void Apply(RE::NiAVObject* a_root, const Profile& a_profile, float a_planarAngle)
		{
			ForEachParticleSystem(a_root, [&](RE::NiParticleSystem* a_system) {
				for (const auto& modifier : a_system->GetParticleSystemRuntimeData().modifierList) {
					if (const auto emitter = netimmerse_cast<RE::NiPSysEmitter*>(modifier.get())) {
						emitter->speed = a_profile.speed;
						emitter->speedVariation = a_profile.speedVariation;
						emitter->declination = Rad(90.0f - a_profile.upAngle);  // measured from straight up
						emitter->declinationVariation = Rad(a_profile.upVariation);
						emitter->planarAngle = a_planarAngle;
						emitter->planarAngleVariation = Rad(a_profile.spread);
						emitter->initialRadius = a_profile.size;
						emitter->radiusVariation = a_profile.sizeVariation;
						emitter->lifeSpan = a_profile.life;
						emitter->lifeSpanVariation = a_profile.lifeVariation;
					} else if (const auto colors = netimmerse_cast<RE::BSPSysSimpleColorModifier*>(modifier.get())) {
						const auto& c = a_profile.color;
						colors->colors[0] = { c[0], c[1], c[2], 0.0f };
						colors->colors[1] = { c[0], c[1], c[2], a_profile.opacity };
						colors->colors[2] = { std::min(c[0] * 1.08f, 1.0f), std::min(c[1] * 1.08f, 1.0f), std::min(c[2] * 1.08f, 1.0f), 0.0f };
						// Fields in file order: fade in, fade out, color1 end, color2 start, color2 end, color3 start.
						colors->color2EndPercent = std::clamp(a_profile.hold, 0.0f, 0.95f);  // colour 2 held until here
						colors->color2StartPercent = 1.0f;                                    // fully colour 3 (transparent) at death
					}
				}
				for (auto controller = a_system->GetControllers(); controller; controller = controller->next.get()) {
					if (const auto emitterCtlr = netimmerse_cast<RE::NiPSysEmitterCtlr*>(controller)) {
						if (const auto birthRate = netimmerse_cast<RE::NiFloatInterpolator*>(emitterCtlr->interpolator.get())) {
							birthRate->floatValue = (static_cast<float>(a_profile.count) + 0.5f) / kEmitDuration;
						}
					}
				}
			});
		}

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

		int PruneAndCountAlive()
		{
			std::erase_if(g_live, [](const RE::NiPointer<RE::BSTempEffectParticle>& e) { return !e || e->age >= e->lifetime; });
			return static_cast<int>(g_live.size());
		}

		struct Pending
		{
			RE::NiPointer<RE::BSTempEffectParticle> effect;
			float                                   expectedSpeed;  // < 0: control puff, nothing to compare
			std::string                             label;
		};
		std::vector<Pending> g_pending;

		// Reads back what spawned clones actually got, once the engine has finished cloning them.
		// Runs on the main thread at each spawn (the engine clones in the background in between).
		void CheckClones()
		{
			std::erase_if(g_pending, [](const Pending& a_pending) {
				const auto& effect = a_pending.effect;
				if (!effect) {
					return true;
				}
				if (!effect->particleObject) {
					if (effect->age < effect->lifetime) {
						return false;  // still cloning: look again next time
					}
					g_lastCheck = std::format("{}: clone never appeared", a_pending.label);
					logger::debug("  puff check: {} (initialized {}, clone task {}, age {:.2f}/{:.2f}, model '{}')", g_lastCheck,
						effect->initialized, effect->cloneTask ? "pending" : "none", effect->age, effect->lifetime,
						effect->modelName ? effect->modelName : "<null>");
					return true;
				}
				if (a_pending.expectedSpeed < 0.0f) {
					g_lastCheck = std::format("{}: clone appeared", a_pending.label);
					logger::debug("  puff check: {}", g_lastCheck);
					return true;
				}
				std::string result = "clone has no emitter";
				ForEachParticleSystem(effect->particleObject.get(), [&](RE::NiParticleSystem* a_system) {
					if (const auto emitter = FindEmitter(a_system)) {
						result = std::format("{}: clone speed {:.1f} (set {:.1f}){}", a_pending.label, emitter->speed, a_pending.expectedSpeed,
							std::abs(emitter->speed - a_pending.expectedSpeed) < 0.01f ? " - edits reach the puffs" : " - MISMATCH");
					}
				});
				g_lastCheck = result;
				logger::debug("  puff check: {}", result);
				return true;
			});
		}

		// a_path must live for the whole session: the engine keeps the pointer and loads the model later.
		void Place(RE::Actor* a_actor, const RE::NiPoint3& a_foot, const std::string& a_path, float a_lifetime, float a_scale,
			float a_expectedSpeed, const std::string& a_label)
		{
			const auto cell = a_actor->GetParentCell();
			if (!cell) {
				return;
			}
			const auto          pos = GroundBelow(a_actor, a_foot);
			const RE::NiMatrix3 upright{};
			const auto          effect = cell->PlaceParticleEffect(a_lifetime, a_path.c_str(), upright, pos, a_scale, 0, nullptr);
			if (effect) {
				g_live.emplace_back(effect);
				if (g_pending.size() < 16) {
					g_pending.push_back({ RE::NiPointer<RE::BSTempEffectParticle>(effect), a_expectedSpeed, a_label });
				}
			}
			logger::debug("  puff {} '{}' -> {}, {} alive", a_label, a_path, effect ? "spawned" : "FAILED", g_live.size());
		}

		void Spawn(RE::Actor* a_actor, const RE::NiPoint3& a_foot, Surface a_surface, const char* a_reason)
		{
			const auto cell = a_actor->GetParentCell();
			if (!cell) {
				return;
			}
			CheckClones();
			const auto& profile = g_profiles[static_cast<std::size_t>(a_surface)];
			if (PruneAndCountAlive() >= kMaxAlive) {
				logger::debug("  puff skipped: {} already alive", kMaxAlive);
				return;
			}

			const auto index = static_cast<std::size_t>(a_surface);
			const int  copy = roundRobin ? g_nextCopy[index]++ % kCopies : 0;
			const auto root = Template(a_surface, copy);
			if (!root) {
				return;
			}

			// Straight behind the actor, plus a little random yaw.
			const float heading = a_actor->GetAngleZ();
			std::uniform_real_distribution<float> jitter(-profile.yawJitter, profile.yawJitter);
			const float behind = std::atan2(-std::cos(heading), -std::sin(heading)) + Rad(jitter(g_rng));
			if (applyEdits) {
				Apply(root, profile, behind);
			}

			Place(a_actor, a_foot, ModelPath(a_surface, copy), profile.life + profile.lifeVariation + 0.5f, 1.0f, profile.speed,
				std::format("{} {}", SurfaceName(a_surface), a_reason));
		}

		// ---- persistence ------------------------------------------------------------------------------------

		void WriteProfile(std::ofstream& a_out, const char* a_section, const Profile& p)
		{
			a_out << "[" << a_section << "]\n"
				  << "bEnabled = " << (p.enabled ? 1 : 0) << "\n"
				  << "iCount = " << p.count << "\n"
				  << "fSpeed = " << p.speed << "\nfSpeedVariation = " << p.speedVariation << "\n"
				  << "fUpAngle = " << p.upAngle << "\nfUpVariation = " << p.upVariation << "\n"
				  << "fSpread = " << p.spread << "\n"
				  << "fSize = " << p.size << "\nfSizeVariation = " << p.sizeVariation << "\n"
				  << "fLife = " << p.life << "\nfLifeVariation = " << p.lifeVariation << "\n"
				  << "fHold = " << p.hold << "\n"
				  << "fRed = " << p.color[0] << "\nfGreen = " << p.color[1] << "\nfBlue = " << p.color[2] << "\n"
				  << "fOpacity = " << p.opacity << "\n"
				  << "fYawJitter = " << p.yawJitter << "\n\n";
		}

		void ReadValue(Profile& p, const std::string& a_key, const std::string& a_value)
		{
			const float v = std::stof(a_value);
			if (a_key == "bEnabled") p.enabled = v != 0.0f;
			else if (a_key == "iCount") p.count = std::clamp(static_cast<int>(v), 1, 6);
			else if (a_key == "fSpeed") p.speed = v;
			else if (a_key == "fSpeedVariation") p.speedVariation = v;
			else if (a_key == "fUpAngle") p.upAngle = v;
			else if (a_key == "fUpVariation") p.upVariation = v;
			else if (a_key == "fSpread") p.spread = v;
			else if (a_key == "fSize") p.size = v;
			else if (a_key == "fSizeVariation") p.sizeVariation = v;
			else if (a_key == "fLife") p.life = v;
			else if (a_key == "fLifeVariation") p.lifeVariation = v;
			else if (a_key == "fHold") p.hold = v;
			else if (a_key == "fRed") p.color[0] = v;
			else if (a_key == "fGreen") p.color[1] = v;
			else if (a_key == "fBlue") p.color[2] = v;
			else if (a_key == "fOpacity") p.opacity = v;
			else if (a_key == "fYawJitter") p.yawJitter = v;
		}
	}

	Profile DefaultProfile(Settings::Surface a_surface)
	{
		Profile p;
		switch (a_surface) {
		case Surface::Snow:  // kicked up behind into the air
			p = { true, 3, 10.0f, 4.0f, 50.0f, 15.0f, 35.0f, 14.0f, 3.0f, 2.0f, 0.3f, 0.10f, { 0.86f, 0.89f, 0.93f }, 0.55f, 15.0f };
			break;
		case Surface::Ash:
			p = { true, 3, 10.0f, 4.0f, 50.0f, 15.0f, 35.0f, 14.0f, 3.0f, 2.4f, 0.3f, 0.10f, { 0.38f, 0.36f, 0.35f }, 0.60f, 15.0f };
			break;
		case Surface::Dirt:  // small, quick, low puff that stays on the ground
			p = { true, 2, 14.0f, 5.0f, 8.0f, 6.0f, 50.0f, 10.0f, 2.0f, 1.0f, 0.2f, 0.0f, { 0.42f, 0.37f, 0.31f }, 0.60f, 15.0f };
			break;
		case Surface::Gravel:
			p = { true, 2, 14.0f, 5.0f, 8.0f, 6.0f, 50.0f, 10.0f, 2.0f, 1.0f, 0.2f, 0.0f, { 0.45f, 0.43f, 0.40f }, 0.55f, 15.0f };
			break;
		case Surface::Grass:
			p = { true, 1, 12.0f, 4.0f, 8.0f, 6.0f, 50.0f, 9.0f, 2.0f, 0.9f, 0.2f, 0.0f, { 0.40f, 0.36f, 0.30f }, 0.35f, 15.0f };
			break;
		case Surface::Sand:
			p = { true, 3, 12.0f, 4.0f, 25.0f, 12.0f, 40.0f, 12.0f, 2.0f, 1.4f, 0.2f, 0.05f, { 0.70f, 0.63f, 0.50f }, 0.55f, 15.0f };
			break;
		case Surface::Mud:  // wet: no dust by default
			p = { false, 1, 8.0f, 3.0f, 10.0f, 5.0f, 40.0f, 8.0f, 2.0f, 0.8f, 0.2f, 0.0f, { 0.30f, 0.26f, 0.22f }, 0.45f, 15.0f };
			break;
		default:
			break;
		}
		return p;
	}

	std::array<Profile, Settings::kSurfaceCount>& Profiles()
	{
		return g_profiles;
	}

	void Load()
	{
		for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
			g_profiles[i] = DefaultProfile(static_cast<Surface>(i));
		}
		std::ifstream in(kIniPath);
		if (!in) {
			return;
		}
		Profile*    current = nullptr;
		std::string line;
		while (std::getline(in, line)) {
			std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
			if (line.empty() || line[0] == ';') {
				continue;
			}
			if (line.front() == '[' && line.back() == ']') {
				current = nullptr;
				for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
					if (line.substr(1, line.size() - 2) == Settings::kSurfaceInfo[i].label) {
						current = &g_profiles[i];
					}
				}
				continue;
			}
			const auto eq = line.find('=');
			if (current && eq != std::string::npos) {
				try {
					ReadValue(*current, line.substr(0, eq), line.substr(eq + 1));
				} catch (...) {
				}
			}
		}
		logger::info("Loaded puff profiles from {}", kIniPath);
	}

	void Save()
	{
		std::ofstream out(kIniPath, std::ios::trunc);
		if (!out) {
			return;
		}
		out << "; Footstep puff profiles per surface (written by the in-game particle lab).\n\n";
		for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
			WriteProfile(out, Settings::kSurfaceInfo[i].label, g_profiles[i]);
		}
	}

	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, RE::MATERIAL_ID a_material)
	{
		if (!enabled) {
			return;
		}
		const auto surface = Footprints::Classify(a_material);
		if (!surface || !Settings::IsOn(*surface) || !g_profiles[static_cast<std::size_t>(*surface)].enabled) {
			return;
		}
		Spawn(a_actor, a_foot, *surface, "step");
	}

	namespace
	{
		template <class F>
		void AtRightFoot(F a_func)
		{
			SKSE::GetTaskInterface()->AddUITask([a_func] {
				const auto player = RE::PlayerCharacter::GetSingleton();
				if (!player || !player->Get3D(false)) {
					return;
				}
				RE::NiPoint3 foot = player->GetPosition();
				static const RE::BSFixedString kRightFoot{ "NPC R Foot [Rft ]"sv };
				if (const auto node = player->Get3D(false)->GetObjectByName(kRightFoot)) {
					foot = node->world.translate;
				}
				a_func(player, foot);
			});
		}
	}

	void PuffNow(Settings::Surface a_surface)
	{
		AtRightFoot([a_surface](RE::Actor* a_player, const RE::NiPoint3& a_foot) { Spawn(a_player, a_foot, a_surface, "button"); });
	}

	void PuffControl(Control a_control)
	{
		// Paths stay alive for the session (see Place). The raw and copied models are never edited.
		static const std::array<std::string, 5> kPaths{
			"Effects\\ImpactEffects\\ImpactArrowWood.nif",  // vanilla effect, from the game's archive
			"SimpleFootprints\\vanilla_copy.nif",             // the same file, unchanged, in our folder
			"SimpleFootprints\\puff_raw.nif",                 // our stripped model, never edited
			"SimpleFootprints\\puff_test_a.nif",              // stripped, pre-loaded by us, not edited
			"SimpleFootprints\\puff_test_b.nif",              // stripped, pre-loaded by us and edited
		};
		static const std::array<std::string, 5> kLabels{ "control vanilla", "control vanilla copy", "control stripped raw",
			"test pre-loaded", "test pre-loaded+edited" };
		static std::array<RE::NiPointer<RE::NiNode>, 5> preloaded;
		const auto i = static_cast<std::size_t>(a_control);
		AtRightFoot([i](RE::Actor* a_player, const RE::NiPoint3& a_foot) {
			CheckClones();
			const auto control = static_cast<Control>(i);
			if (control == Control::Preloaded || control == Control::PreloadedEdited) {
				if (!preloaded[i]) {
					RE::BSModelDB::DBTraits::ArgsType args{};
					const auto result = RE::BSModelDB::Demand(kPaths[i].c_str(), preloaded[i], args);
					logger::info("Pre-loaded '{}' -> {} (error code {})", kPaths[i], preloaded[i] ? "ok" : "FAILED", static_cast<int>(result));
				}
				if (control == Control::PreloadedEdited && preloaded[i]) {
					const float heading = a_player->GetAngleZ();
					Apply(preloaded[i].get(), g_profiles[static_cast<std::size_t>(Surface::Snow)], std::atan2(-std::cos(heading), -std::sin(heading)));
				}
			}
			Place(a_player, a_foot, kPaths[i], 3.0f, 2.0f, -1.0f, kLabels[i]);
		});
	}

	Stats GetStats()
	{
		return { PruneAndCountAlive(), g_lastCheck };
	}
}
