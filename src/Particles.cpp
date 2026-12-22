#include "Particles.h"

#include "Footprints.h"
#include "PuffLayout.h"

#include <cstring>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <fstream>
#include <map>
#include <numbers>
#include <random>

namespace Particles
{
	namespace
	{
		using Surface = Settings::Surface;

		constexpr float kEmitDuration = 1.0f / 15;  // the vanilla emitter is switched on for this long per puff
		constexpr auto  kIniPath = "Data/SKSE/Plugins/SimpleFootprints_Particles.ini";
		constexpr auto  kRawModel = "Data/Meshes/SimpleFootprints/puff_raw.nif";
		constexpr auto  kLabFolder = "Data/Meshes/SimpleFootprints/lab";

		// Loading a puff model ourselves (BSModelDB::Demand) stops the engine spawning it, so loaded models are never
		// touched. Instead each profile is written into its own copy of puff_raw.nif under a new name (the engine
		// caches models by name, so a new name always loads fresh) and the engine spawns that copy.
		// The engine runs only one puff per model file at a time (a second spawn of a file whose puff is still
		// alive never initializes), so every profile is written as kMaxAlive identical copies used in turn.
		struct LabModel
		{
			std::optional<Profile>                       writtenFrom;  // the profile the current files were written from
			std::array<const std::string*, kMaxAlive>    paths{};
			std::size_t                                  next{ 0 };
		};

		std::array<Profile, Settings::kSurfaceCount>         g_profiles{};
		std::array<LabModel, Settings::kSurfaceCount>        g_models{};
		std::vector<char>                                    g_raw;
		bool                                                 g_rawLoaded = false;
		using Clock = std::chrono::steady_clock;
		struct Live
		{
			RE::NiPointer<RE::BSTempEffectParticle> effect;
			Clock::time_point                       expires;  // own clock: the cap must not depend on the engine ageing it
			std::string                             label;
			bool                                    checked{ false };
		};
		std::vector<Live> g_live;  // main thread only
		std::atomic<int>  g_alive{ 0 };
		std::mutex        g_lastCheckLock;
		std::string       g_lastCheck = "no puff yet";

		void SetLastCheck(std::string a_text)
		{
			logger::debug("  puff check: {}", a_text);
			std::scoped_lock lock(g_lastCheckLock);
			g_lastCheck = std::move(a_text);
		}
		std::mt19937                                         g_rng{ std::random_device{}() };

		float Rad(float a_degrees) { return a_degrees * std::numbers::pi_v<float> / 180.0f; }

		std::string SurfaceName(Surface a_surface)
		{
			std::string name = Settings::kSurfaceInfo[static_cast<std::size_t>(a_surface)].label;
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return name;
		}

		bool LoadRaw()
		{
			if (g_rawLoaded) {
				return !g_raw.empty();
			}
			g_rawLoaded = true;
			std::ifstream in(kRawModel, std::ios::binary);
			g_raw.assign(std::istreambuf_iterator<char>(in), {});
			if (g_raw.size() != PuffLayout::kFileSize) {
				logger::error("Puff model '{}' is {} bytes, expected {}: rerun tools/make_puff.py", kRawModel, g_raw.size(), PuffLayout::kFileSize);
				g_raw.clear();
				return false;
			}
			return true;
		}

		void Put(std::vector<char>& a_bytes, std::size_t a_offset, std::initializer_list<float> a_values)
		{
			for (const float v : a_values) {
				std::memcpy(a_bytes.data() + a_offset, &v, sizeof(float));
				a_offset += sizeof(float);
			}
		}

		// A copy of puff_raw.nif with a_profile written in, using a_count particles at a_opacity (picked per copy).
		// The emitter's planar angle stays 0 (its local +X): the direction comes from how the puff is placed.
		std::vector<char> Patched(const Profile& p, int a_count, float a_opacity)
		{
			auto bytes = g_raw;
			Put(bytes, PuffLayout::kEmitter, {
				p.speed.Mid(), p.speed.Half(),
				Rad(90.0f - p.upAngle.Mid()), Rad(p.upAngle.Half()),  // declination is measured from straight up
				0.0f, Rad(p.spread),
			});
			Put(bytes, PuffLayout::kEmitter + 40, { p.size.Mid(), p.size.Half(), p.life.Mid(), p.life.Half() });
			const auto& c = p.color;
			// Colour 2 (full opacity) until "hold", then fading to colour 3 (transparent) at death.
			Put(bytes, PuffLayout::kColorModifier + 8, { 0.0f, 0.0f, std::clamp(p.hold, 0.0f, 0.95f), 1.0f });
			Put(bytes, PuffLayout::kColorModifier + 24, {
				c[0], c[1], c[2], 0.0f,
				c[0], c[1], c[2], a_opacity,
				std::min(c[0] * 1.08f, 1.0f), std::min(c[1] * 1.08f, 1.0f), std::min(c[2] * 1.08f, 1.0f), 0.0f,
			});
			Put(bytes, PuffLayout::kBirthRate, { (static_cast<float>(a_count) + 0.5f) / kEmitDuration });

			// Scene lighting, as vanilla outdoor ambient effects (blowing snow, fog, ash) have it: Effect Lighting
			// (flags2 bit 30) and External Emittance (flags1 bit 29), scaled by the lighting influence byte.
			std::uint32_t flags[2];
			std::memcpy(flags, bytes.data() + PuffLayout::kShaderFlags, sizeof(flags));
			const bool lit = p.lighting > 0.0f;
			flags[0] = lit ? (flags[0] | (1u << 29)) : (flags[0] & ~(1u << 29));
			flags[1] = lit ? (flags[1] | (1u << 30)) : (flags[1] & ~(1u << 30));
			std::memcpy(bytes.data() + PuffLayout::kShaderFlags, flags, sizeof(flags));
			bytes[PuffLayout::kLightingInfluence] = static_cast<char>(static_cast<std::uint8_t>(std::lround(std::clamp(p.lighting, 0.0f, 1.0f) * 255.0f)));
			return bytes;
		}

		// Count and opacity for each model copy: spread evenly over their ranges, in shuffled order.
		std::vector<std::pair<int, float>> PerCopy(const Profile& p, std::size_t a_copies)
		{
			std::vector<std::pair<int, float>> picks;
			for (std::size_t i = 0; i < a_copies; ++i) {
				const float t = a_copies > 1 ? static_cast<float>(i) / static_cast<float>(a_copies - 1) : 0.5f;
				const int   count = static_cast<int>(std::lround(p.countMin + t * (p.countMax - p.countMin)));
				picks.emplace_back(count, 0.0f);
			}
			std::ranges::shuffle(picks, g_rng);
			for (std::size_t i = 0; i < a_copies; ++i) {
				const float t = a_copies > 1 ? static_cast<float>(i) / static_cast<float>(a_copies - 1) : 0.5f;
				picks[i].second = p.opacity.min + t * (p.opacity.max - p.opacity.min);
			}
			std::ranges::shuffle(picks, g_rng);  // independent of the count order
			return picks;
		}

		// The game only loads model files that existed when it started (files created later are never found), so the
		// lab rewrites a fixed pool of shipped files in place, taking the next kMaxAlive of them for each profile
		// change. Cycling through the whole pool keeps a reused file's old model long out of the engine's cache.
		const std::string& SlotPath(std::size_t a_slot)
		{
			static const auto paths = [] {
				std::array<std::string, PuffLayout::kLabSlots> all;
				for (std::size_t i = 0; i < all.size(); ++i) {
					all[i] = std::format("SimpleFootprints\\lab\\slot_{:03}.nif", i);
				}
				return all;
			}();
			return paths[a_slot];
		}

		// The next model copy for a_surface's current profile, written first if the profile changed.
		const std::string* ModelFor(Surface a_surface)
		{
			static std::size_t nextSlot = 0;
			auto&              model = g_models[static_cast<std::size_t>(a_surface)];
			const auto&        profile = g_profiles[static_cast<std::size_t>(a_surface)];
			if (!model.paths[0] || model.writtenFrom != profile) {
				if (!LoadRaw()) {
					return nullptr;
				}
				const auto picks = PerCopy(profile, model.paths.size());
				for (std::size_t copy = 0; copy < model.paths.size(); ++copy) {
					auto&             path = model.paths[copy];
					const auto        bytes = Patched(profile, picks[copy].first, picks[copy].second);
					const std::size_t slot = nextSlot++ % PuffLayout::kLabSlots;
					const auto        file = std::format("{}/slot_{:03}.nif", kLabFolder, slot);
					std::ofstream     out(file, std::ios::binary | std::ios::trunc);
					out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
					if (!out) {
						logger::error("Could not write puff model {}", file);
						model.paths[0] = nullptr;
						return nullptr;
					}
					path = &SlotPath(slot);
				}
				model.writtenFrom = profile;
				model.next = 0;
				logger::debug("  wrote {} puff models for {} ({} .. {})", model.paths.size(), SurfaceName(a_surface), *model.paths.front(), *model.paths.back());
			}
			const auto path = model.paths[model.next];
			model.next = (model.next + 1) % model.paths.size();
			return path;
		}

		// ---- impact route: the engine's own way to show a particle model where a ray hits a surface (as arrow dust)

		struct PuffImpact
		{
			RE::BGSImpactData*    impact{ nullptr };
			RE::BGSImpactDataSet* set{ nullptr };  // every material -> impact (the surface is already known)
		};
		std::array<PuffImpact, Settings::kSurfaceCount> g_impacts{};

		template <class T>
		T* NewForm()
		{
			const auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<T>();
			return factory ? factory->Create() : nullptr;
		}

		// The vanilla impact that plays ImpactArrowWood.nif: its placement settings are the base for ours.
		RE::BGSImpactData* VanillaPuffImpact()
		{
			static RE::BGSImpactData* found = [] {
				for (const auto impact : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSImpactData>()) {
					const auto model = impact ? impact->GetModel() : nullptr;
					std::string lower = model ? model : "";
					std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					if (lower.find("impactarrowwood") != std::string::npos) {
						logger::info("Puff impact based on vanilla impact {:08X} '{}'", impact->GetFormID(), model);
						return impact;
					}
				}
				logger::error("No vanilla ImpactArrowWood impact found");
				return static_cast<RE::BGSImpactData*>(nullptr);
			}();
			return found;
		}

		PuffImpact* ImpactFor(Surface a_surface)
		{
			auto& entry = g_impacts[static_cast<std::size_t>(a_surface)];
			if (entry.set) {
				return &entry;
			}
			const auto vanilla = VanillaPuffImpact();
			entry.impact = vanilla ? NewForm<RE::BGSImpactData>() : nullptr;
			entry.set = entry.impact ? NewForm<RE::BGSImpactDataSet>() : nullptr;
			if (!entry.set) {
				logger::error("Could not create the puff impact for {}", SurfaceName(a_surface));
				return nullptr;
			}
			const auto impact = entry.impact;
			impact->data = vanilla->data;
			impact->data.soundLevel = RE::SOUND_LEVEL::kSilent;
			impact->data.flags.set(RE::BGSImpactData::IMPACT_DATA_DATA::Flag::kNoDecalData);  // particles only
			impact->dData = vanilla->dData;
			impact->decalTextureSet = nullptr;
			impact->decalTextureSet2 = nullptr;
			impact->sound1 = nullptr;
			impact->sound2 = nullptr;
			impact->hazard = nullptr;
			for (const auto type : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSMaterialType>()) {
				if (type) {
					entry.set->impactMap.insert_or_assign(type, impact);
				}
			}
			logger::info("Puff impact for {} ready (vanilla orientation {}, duration {:.2f}, {} materials)", SurfaceName(a_surface),
				static_cast<int>(vanilla->data.orient.get()), vanilla->data.effectDuration, entry.set->impactMap.size());
			return &entry;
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

		// Main thread. Reports whether each puff got its model, then drops expired puffs.
		int PruneAndCountAlive()
		{
			const auto now = Clock::now();
			std::erase_if(g_live, [&](Live& a_live) {
				const auto& effect = a_live.effect;
				if (!a_live.checked && effect && effect->particleObject) {
					a_live.checked = true;
					SetLastCheck(std::format("{}: shown (engine age {:.2f}s)", a_live.label, effect->age));
				}
				if (now < a_live.expires) {
					return false;
				}
				if (!a_live.checked) {
					SetLastCheck(std::format("{}: model never appeared (engine age {:.2f}s, initialized {})", a_live.label,
						effect ? effect->age : -1.0f, effect && effect->initialized));
				}
				return true;
			});
			g_alive = static_cast<int>(g_live.size());
			return g_alive;
		}

		void Spawn(RE::Actor* a_actor, const RE::NiPoint3& a_foot, const char* a_footNode, Surface a_surface, const char* a_reason)
		{
			const auto cell = a_actor->GetParentCell();
			if (!cell) {
				return;
			}
			if (PruneAndCountAlive() >= kMaxAlive) {
				logger::debug("  puff skipped: {} already alive", kMaxAlive);
				return;
			}
			const auto path = ModelFor(a_surface);
			if (!path) {
				return;
			}
			const auto& profile = g_profiles[static_cast<std::size_t>(a_surface)];
			const float lifetime = profile.life.max + 0.5f;
			const auto  label = std::format("{} {}", SurfaceName(a_surface), a_reason);
			std::uniform_real_distribution<float> jitter(-profile.yawJitter, profile.yawJitter);
			const float heading = a_actor->GetAngleZ() + Rad(aimOffset + jitter(g_rng));
			RE::BSTempEffectParticle* effect = nullptr;
			bool                      played = false;

			if (method == Method::Impact) {
				const auto entry = ImpactFor(a_surface);
				if (!entry) {
					return;
				}
				entry->impact->SetModel(path->c_str());
				entry->impact->data.effectDuration = lifetime;
				entry->impact->data.orient = static_cast<RE::BGSImpactData::ORIENTATION>(std::clamp(orientation.load(), 0, 2));
				// Pick ray from the foot: straight down, tilted towards "behind" by backTilt (orients the puff when the
				// impact follows the projectile vector).
				const RE::NiPoint3 behind{ -std::sin(heading), -std::cos(heading), 0.0f };
				RE::NiPoint3       direction = RE::NiPoint3{ 0.0f, 0.0f, -1.0f } + behind * backTilt.load();
				direction.Unitize();
				const auto impacts = RE::BGSImpactManager::GetSingleton();
				played = impacts && impacts->PlayImpactEffect(a_actor, entry->set, a_footNode, direction, 96.0f, false, false);
			} else {
				// The emitter sprays around its local +X. With Z rotation r (as for a placed reference), local +X points
				// along (cos r, -sin r); behind heading h is (-sin h, -cos h), which is r = h + 90 deg.
				RE::NiMatrix3 rotation;
				rotation.EulerAnglesToAxesZXY(0.0f, 0.0f, heading + Rad(90.0f));
				effect = cell->PlaceParticleEffect(lifetime, path->c_str(), rotation, GroundBelow(a_actor, a_foot), 1.0f, 0, nullptr);
				played = effect != nullptr;
			}
			if (played) {
				const auto ms = std::chrono::milliseconds(static_cast<int>((lifetime + 0.5f) * 1000.0f));
				g_live.push_back({ RE::NiPointer<RE::BSTempEffectParticle>(effect), Clock::now() + ms, label, effect == nullptr });
				g_alive = static_cast<int>(g_live.size());
				if (!effect) {
					SetLastCheck(std::format("{}: impact played", label));
				}
			} else if (method == Method::Impact) {
				SetLastCheck(std::format("{}: impact not played (no ground under the foot?)", label));
			}
			logger::debug("  puff {} via {} '{}' -> {}, {} alive", label, method == Method::Impact ? "impact" : "direct", *path,
				played ? "played" : "FAILED", g_live.size());
		}

		// ---- persistence ------------------------------------------------------------------------------------

		void WriteProfile(std::ofstream& a_out, const char* a_section, const Profile& p)
		{
			const auto range = [&](const char* a_key, const Range& a_range) {
				a_out << "f" << a_key << "Min = " << a_range.min << "\nf" << a_key << "Max = " << a_range.max << "\n";
			};
			a_out << "[" << a_section << "]\n"
				  << "bEnabled = " << (p.enabled ? 1 : 0) << "\n"
				  << "iCountMin = " << p.countMin << "\niCountMax = " << p.countMax << "\n";
			range("Speed", p.speed);
			range("UpAngle", p.upAngle);
			a_out << "fSpread = " << p.spread << "\n";
			range("Size", p.size);
			range("Life", p.life);
			a_out << "fHold = " << p.hold << "\n"
				  << "fRed = " << p.color[0] << "\nfGreen = " << p.color[1] << "\nfBlue = " << p.color[2] << "\n";
			range("Opacity", p.opacity);
			a_out << "fLighting = " << p.lighting << "\n";
			a_out << "fYawJitter = " << p.yawJitter << "\n\n";
		}

		// Builds a profile from one INI section. Also reads the older value + variation keys (centre +- variation).
		void ReadProfile(Profile& p, const std::map<std::string, float>& a_values)
		{
			const auto get = [&](const char* a_key) -> std::optional<float> {
				const auto it = a_values.find(a_key);
				return it == a_values.end() ? std::nullopt : std::optional<float>(it->second);
			};
			const auto range = [&](Range& a_range, const char* a_name, const char* a_oldValue, const char* a_oldVariation) {
				const std::string name = a_name;
				if (const auto lo = get(("f" + name + "Min").c_str())) {
					a_range.min = *lo;
				}
				if (const auto hi = get(("f" + name + "Max").c_str())) {
					a_range.max = *hi;
				}
				if (const auto old = get(a_oldValue)) {
					const float variation = a_oldVariation ? get(a_oldVariation).value_or(0.0f) : 0.0f;
					a_range = { *old - variation, *old + variation };
				}
				if (a_range.min > a_range.max) {
					std::swap(a_range.min, a_range.max);
				}
			};
			if (const auto v = get("bEnabled")) p.enabled = *v != 0.0f;
			if (const auto v = get("iCount")) p.countMin = p.countMax = static_cast<int>(*v);
			if (const auto v = get("iCountMin")) p.countMin = static_cast<int>(*v);
			if (const auto v = get("iCountMax")) p.countMax = static_cast<int>(*v);
			p.countMin = std::clamp(p.countMin, 1, 6);
			p.countMax = std::clamp(p.countMax, p.countMin, 6);
			range(p.speed, "Speed", "fSpeed", "fSpeedVariation");
			range(p.upAngle, "UpAngle", "fUpAngle", "fUpVariation");
			range(p.size, "Size", "fSize", "fSizeVariation");
			range(p.life, "Life", "fLife", "fLifeVariation");
			range(p.opacity, "Opacity", "fOpacity", nullptr);
			if (const auto v = get("fSpread")) p.spread = *v;
			if (const auto v = get("fHold")) p.hold = *v;
			if (const auto v = get("fRed")) p.color[0] = *v;
			if (const auto v = get("fGreen")) p.color[1] = *v;
			if (const auto v = get("fBlue")) p.color[2] = *v;
			if (const auto v = get("fYawJitter")) p.yawJitter = *v;
			if (const auto v = get("fLighting")) p.lighting = std::clamp(*v, 0.0f, 1.0f);
		}

		void ReadLab(const std::map<std::string, float>& a_values)
		{
			for (const auto& [key, v] : a_values) {
				if (key == "iMethod") method = v == 1.0f ? Method::Direct : Method::Impact;
				else if (key == "iOrientation") orientation = std::clamp(static_cast<int>(v), 0, 2);
				else if (key == "fBackTilt") backTilt = v;
				else if (key == "fAimOffset") aimOffset = v;
			}
		}
	}

	Profile DefaultProfile(Settings::Surface a_surface)
	{
		// enabled, count min/max, speed, up angle, spread, size, life, hold, colour, opacity, lighting, yaw jitter
		switch (a_surface) {
		case Surface::Snow:  // kicked up behind into the air (tuned in game)
			return { true, 6, 6, { 30.0f, 90.0f }, { 10.0f, 10.0f }, 145.0f, { 40.0f, 120.0f }, { 1.0f, 3.0f }, 0.10f, { 0.858f, 0.919f, 1.0f }, { 0.45f, 0.45f }, 1.0f, 15.0f };
		case Surface::Ash:
			return { true, 3, 3, { 6.0f, 14.0f }, { 35.0f, 65.0f }, 35.0f, { 11.0f, 17.0f }, { 2.1f, 2.7f }, 0.10f, { 0.38f, 0.36f, 0.35f }, { 0.60f, 0.60f }, 1.0f, 15.0f };
		case Surface::Dirt:  // small, quick, low puff that stays on the ground
			return { true, 2, 2, { 9.0f, 19.0f }, { 2.0f, 14.0f }, 50.0f, { 8.0f, 12.0f }, { 0.8f, 1.2f }, 0.0f, { 0.42f, 0.37f, 0.31f }, { 0.60f, 0.60f }, 1.0f, 15.0f };
		case Surface::Gravel:
			return { true, 2, 2, { 9.0f, 19.0f }, { 2.0f, 14.0f }, 50.0f, { 8.0f, 12.0f }, { 0.8f, 1.2f }, 0.0f, { 0.45f, 0.43f, 0.40f }, { 0.55f, 0.55f }, 1.0f, 15.0f };
		case Surface::Grass:
			return { true, 1, 1, { 8.0f, 16.0f }, { 2.0f, 14.0f }, 50.0f, { 7.0f, 11.0f }, { 0.7f, 1.1f }, 0.0f, { 0.40f, 0.36f, 0.30f }, { 0.35f, 0.35f }, 1.0f, 15.0f };
		case Surface::Sand:
			return { true, 3, 3, { 8.0f, 16.0f }, { 13.0f, 37.0f }, 40.0f, { 10.0f, 14.0f }, { 1.2f, 1.6f }, 0.05f, { 0.70f, 0.63f, 0.50f }, { 0.55f, 0.55f }, 1.0f, 15.0f };
		case Surface::Mud:  // wet: no dust by default
			return { false, 1, 1, { 5.0f, 11.0f }, { 5.0f, 15.0f }, 40.0f, { 6.0f, 10.0f }, { 0.6f, 1.0f }, 0.0f, { 0.30f, 0.26f, 0.22f }, { 0.45f, 0.45f }, 1.0f, 15.0f };
		default:
			return {};
		}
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
		std::map<std::string, std::map<std::string, float>> sections;
		std::string                                         section;
		std::string                                         line;
		while (std::getline(in, line)) {
			std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
			if (line.empty() || line[0] == ';') {
				continue;
			}
			if (line.front() == '[' && line.back() == ']') {
				section = line.substr(1, line.size() - 2);
				continue;
			}
			const auto eq = line.find('=');
			if (eq != std::string::npos) {
				try {
					sections[section][line.substr(0, eq)] = std::stof(line.substr(eq + 1));
				} catch (...) {
				}
			}
		}
		for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
			if (const auto it = sections.find(Settings::kSurfaceInfo[i].label); it != sections.end()) {
				ReadProfile(g_profiles[i], it->second);
			}
		}
		if (const auto it = sections.find("Lab"); it != sections.end()) {
			ReadLab(it->second);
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
		out << "[Lab]\n"
			<< "iMethod = " << (method == Method::Direct ? 1 : 0) << "\n"
			<< "iOrientation = " << orientation.load() << "\n"
			<< "fBackTilt = " << backTilt.load() << "\n"
			<< "fAimOffset = " << aimOffset.load() << "\n";
	}

	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, const char* a_footNode, RE::MATERIAL_ID a_material)
	{
		if (!enabled) {
			return;
		}
		const auto surface = Footprints::Classify(a_material);
		if (!surface || !Settings::IsOn(*surface) || !g_profiles[static_cast<std::size_t>(*surface)].enabled) {
			return;
		}
		Spawn(a_actor, a_foot, a_footNode, *surface, "step");
	}

	void PuffNow(Settings::Surface a_surface)
	{
		SKSE::GetTaskInterface()->AddUITask([a_surface] {
			const auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->Get3D(false)) {
				return;
			}
			RE::NiPoint3 foot = player->GetPosition();
			static const RE::BSFixedString kRightFoot{ "NPC R Foot [Rft ]"sv };
			if (const auto node = player->Get3D(false)->GetObjectByName(kRightFoot)) {
				foot = node->world.translate;
			}
			Spawn(player, foot, kRightFoot.c_str(), a_surface, "button");
		});
	}

	Stats GetStats()
	{
		// Called by the menu (render thread): ask the main thread to drop expired puffs (one request in flight at a time).
		static std::atomic<bool> queued{ false };
		if (!queued.exchange(true)) {
			SKSE::GetTaskInterface()->AddUITask([] {
				PruneAndCountAlive();
				queued = false;
			});
		}
		std::scoped_lock lock(g_lastCheckLock);
		return { g_alive.load(), g_lastCheck };
	}
}
