#include "Settings.h"

#include <fstream>
#include <sstream>

namespace Settings
{
	namespace
	{
		// Relative to the game's working directory; MO2's VFS maps it to the mod's own folder.
		constexpr auto kIniPath = "Data/SKSE/Plugins/SimpleFootprints.ini";

		std::string Trim(std::string s)
		{
			constexpr auto ws = " \t\r\n";
			s.erase(0, s.find_first_not_of(ws));
			const auto end = s.find_last_not_of(ws);
			s.erase(end == std::string::npos ? 0 : end + 1);
			return s;
		}

		bool ParseBool(const std::string& v)
		{
			return v == "1" || v == "true" || v == "True" || v == "TRUE";
		}

		// bPuff<Surface> or s<Surface>PuffColor -> (puff surface index, is colour).
		std::optional<std::pair<std::size_t, bool>> PuffKey(const std::string& a_key)
		{
			for (std::size_t i = 0; i < kPuffSurfaceCount; ++i) {
				const std::string label = kPuffSurfaceLabels[i];
				if (a_key == "bPuff" + label) {
					return std::pair{ i, false };
				}
				if (a_key == "s" + label + "PuffColor") {
					return std::pair{ i, true };
				}
			}
			return std::nullopt;
		}

		// "r, g, b" (0-255).
		void ParseColor(const std::string& a_value, std::array<std::atomic<int>, 3>& a_color)
		{
			std::stringstream ss(a_value);
			std::string       part;
			for (std::size_t c = 0; c < 3 && std::getline(ss, part, ','); ++c) {
				a_color[c] = std::clamp(std::stoi(Trim(part)), 0, 255);
			}
		}
	}

	void Load()
	{
		ResetToDefaults();

		std::ifstream in(kIniPath);
		if (!in) {
			logger::info("No INI at {}, using defaults", kIniPath);
			return;
		}

		std::string line;
		while (std::getline(in, line)) {
			line = Trim(line);
			if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
				continue;
			}
			const auto eq = line.find('=');
			if (eq == std::string::npos) {
				continue;
			}
			const auto key = Trim(line.substr(0, eq));
			auto       value = Trim(line.substr(eq + 1));
			if (const auto c = value.find(';'); c != std::string::npos) {
				value = Trim(value.substr(0, c));
			}

			try {
				if (key == "bEnabled") {
					enabled = ParseBool(value);
				} else if (key == "fSize") {
					size = std::clamp(std::stof(value), kMinSize, kMaxSize);
				} else if (key == "fMinStepInterval") {
					minStepInterval = std::clamp(std::stof(value), 0.0f, 1.0f);
				} else if (key == "fMinSpacing") {
					minSpacing = std::clamp(std::stof(value), 0.0f, kMaxSpacing);
				} else if (key == "bVerboseLog") {
					verboseLog = ParseBool(value);
				} else if (key == "bLandingPuff") {
					landingPuff = ParseBool(value);
				} else if (key == "fPuffStrength") {
					puffStrength = std::clamp(std::stof(value), 0.0f, kMaxPuffStrength);
				} else if (const auto puff = PuffKey(key)) {
					const auto& [index, isColor] = *puff;
					if (isColor) {
						ParseColor(value, puffColor[index]);
					} else {
						puffOn[index] = ParseBool(value);
					}
				} else {
					for (std::size_t i = 0; i < kSurfaceCount; ++i) {
						if (key == kSurfaceInfo[i].iniKey) {
							surfaceOn[i] = ParseBool(value);
						}
					}
				}
			} catch (...) {
				logger::warn("Could not parse INI value '{}' for key '{}'", value, key);
			}
		}

		std::string surfaces;
		for (std::size_t i = 0; i < kSurfaceCount; ++i) {
			if (surfaceOn[i]) {
				surfaces += surfaces.empty() ? "" : ", ";
				surfaces += kSurfaceInfo[i].label;
			}
		}
		logger::info("Settings: bEnabled={} fSize={} fMinSpacing={} fMinStepInterval={} bVerboseLog={} surfaces=[{}]",
			enabled.load(), size.load(), minSpacing.load(), minStepInterval.load(), verboseLog.load(), surfaces);
	}

	void Save()
	{
		std::ofstream out(kIniPath, std::ios::trunc);
		if (!out) {
			logger::warn("Could not write INI to {}", kIniPath);
			return;
		}
		out << "[General]\n"
			<< "; Master switch.\n"
			<< "bEnabled = " << (enabled ? 1 : 0) << "\n"
			<< "; Footprint length in game units (4-64). Width is half of it.\n"
			<< "fSize = " << size.load() << "\n"
			<< "; Minimum distance (game units) between two prints of the same foot. Skips prints from\n"
			<< "; shuffling or turning in place, so they don't use up the game's shared decal budget.\n"
			<< "fMinSpacing = " << minSpacing.load() << "\n"
			<< "; Minimum seconds between two prints of the same foot.\n"
			<< "fMinStepInterval = " << minStepInterval.load() << "\n"
			<< "; Log every footstep (foot, ground material, placement) to SimpleFootprints.log. For troubleshooting.\n"
			<< "bVerboseLog = " << (verboseLog ? 1 : 0) << "\n"
			<< "\n[Surfaces]\n"
			<< "; Soft ground that takes footprints. Stone, wood, metal, ice, carpet, water etc. never do.\n";
		for (std::size_t i = 0; i < kSurfaceCount; ++i) {
			out << kSurfaceInfo[i].iniKey << " = " << (surfaceOn[i] ? 1 : 0) << "\n";
		}
		out << "\n[Puffs]\n"
			<< "; Little clouds kicked up by footsteps on snow and ash (not on objects such as bridges or rocks).\n";
		for (std::size_t i = 0; i < kPuffSurfaceCount; ++i) {
			out << "bPuff" << kPuffSurfaceLabels[i] << " = " << (puffOn[i] ? 1 : 0) << "\n";
		}
		out << "; A bigger puff when landing from a jump.\n"
			<< "bLandingPuff = " << (landingPuff ? 1 : 0) << "\n"
			<< "; Opacity multiplier (0-" << kMaxPuffStrength << "), for lighting or texture mods that make puffs too faint or strong.\n"
			<< "fPuffStrength = " << puffStrength.load() << "\n"
			<< "; Puff colours, red, green, blue (0-255). Scene lighting tints them further (darker and bluer at night).\n";
		for (std::size_t i = 0; i < kPuffSurfaceCount; ++i) {
			out << "s" << kPuffSurfaceLabels[i] << "PuffColor = " << puffColor[i][0].load() << ", " << puffColor[i][1].load() << ", "
				<< puffColor[i][2].load() << "\n";
		}
	}

	void ResetToDefaults()
	{
		enabled = Defaults::enabled;
		size = Defaults::size;
		minStepInterval = Defaults::minStepInterval;
		minSpacing = Defaults::minSpacing;
		verboseLog = Defaults::verboseLog;
		for (std::size_t i = 0; i < kSurfaceCount; ++i) {
			surfaceOn[i] = kSurfaceInfo[i].defaultOn;
		}
		landingPuff = Defaults::landingPuff;
		puffStrength = PuffData::kDefaultStrength;
		for (std::size_t i = 0; i < kPuffSurfaceCount; ++i) {
			puffOn[i] = true;
			for (std::size_t c = 0; c < 3; ++c) {
				puffColor[i][c] = PuffData::kSurfaces[i].color[c];
			}
		}
	}

	void ApplyLogLevel()
	{
		spdlog::set_level(verboseLog ? spdlog::level::debug : spdlog::level::info);
		spdlog::flush_on(verboseLog ? spdlog::level::debug : spdlog::level::info);
	}
}
