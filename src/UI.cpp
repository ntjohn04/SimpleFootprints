// In-game settings page via SKSE Menu Framework (optional: does nothing if it isn't installed).
// Kept in its own file because the framework header pulls in <windows.h>.
#include "UI.h"

#include "Footprints.h"
#include "Particles.h"
#include "Settings.h"

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// The framework header calls GetModuleHandle with a wide string; this project isn't built as UNICODE.
#undef GetModuleHandle
#define GetModuleHandle GetModuleHandleW
#include "SKSEMenuFramework.h"

namespace UI
{
	namespace
	{
		bool Checkbox(const char* a_label, std::atomic<bool>& a_value)
		{
			bool v = a_value;
			if (ImGui::Checkbox(a_label, &v)) {
				a_value = v;
				Settings::Save();
				return true;
			}
			return false;
		}

		bool SliderSetting(const char* a_label, std::atomic<float>& a_value, float a_min, float a_max, const char* a_format)
		{
			float v = a_value;
			if (ImGui::SliderFloat(a_label, &v, a_min, a_max, a_format)) {
				a_value = v;
			}
			const bool released = ImGui::IsItemDeactivatedAfterEdit();
			if (released) {
				Settings::Save();
			}
			return released;
		}

		// Colour picker for one puff surface (0-255 in the INI). The framework's ColorEdit3 wrapper passes col[3] by
		// value instead of the pointer and crashes; ColorEdit4 is wrapped correctly (alpha hidden).
		bool PuffColor(std::size_t a_surface)
		{
			auto& stored = Settings::puffColor[a_surface];
			float rgba[4]{ stored[0] / 255.0f, stored[1] / 255.0f, stored[2] / 255.0f, 1.0f };
			const auto label = std::format("{} puff colour", Settings::kPuffSurfaceLabels[a_surface]);
			if (ImGui::ColorEdit4(label.c_str(), rgba, ImGuiColorEditFlags_NoAlpha)) {
				for (std::size_t c = 0; c < 3; ++c) {
					stored[c] = static_cast<int>(std::lround(std::clamp(rgba[c], 0.0f, 1.0f) * 255.0f));
				}
				return true;
			}
			return false;
		}

		void __stdcall Render()
		{
			Checkbox("Enabled", Settings::enabled);

			SliderSetting("Footprint length", Settings::size, Settings::kMinSize, Settings::kMaxSize, "%.0f units");
			SliderSetting("Minimum spacing", Settings::minSpacing, 0.0f, Settings::kMaxSpacing, "%.0f units");
			ImGui::SetItemTooltip("No new print if that foot's last print is closer than this\n(shuffling, turning in place).");

			ImGui::SeparatorText("Footprints on");
			for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
				if (Checkbox(Settings::kSurfaceInfo[i].label, Settings::surfaceOn[i])) {
					Footprints::RefreshSurfaces();
				}
				if (i % 4 != 3 && i + 1 < Settings::kSurfaceCount) {
					ImGui::SameLine(static_cast<float>((i % 4 + 1) * 110));
				}
			}
			ImGui::TextDisabled("Stone, wood, metal, ice, carpet and water never get footprints.");

			ImGui::SeparatorText("Puffs");
			for (std::size_t i = 0; i < Settings::kPuffSurfaceCount; ++i) {
				const auto label = std::format("Puffs on {}", Settings::kPuffSurfaceLabels[i]);
				if (Checkbox(label.c_str(), Settings::puffOn[i])) {
					Particles::RefreshSurfaces();
				}
				ImGui::SameLine(static_cast<float>((i + 1) * 160));
			}
			Checkbox("Landing puff", Settings::landingPuff);
			ImGui::SetItemTooltip("A bigger puff when you land from a jump.");

			if (SliderSetting("Puff strength", Settings::puffStrength, 0.0f, Settings::kMaxPuffStrength, "%.2f")) {
				Particles::LookChanged();
			}
			ImGui::SetItemTooltip("Opacity of the puffs. Raise it if your lighting or textures make them hard to see.");
			// Colours apply once a pick is finished (not on every drag step): each change writes a fresh set of puff files.
			static bool colorEdited = false;
			for (std::size_t i = 0; i < Settings::kPuffSurfaceCount; ++i) {
				colorEdited |= PuffColor(i);
			}
			if (colorEdited && !ImGui::IsAnyItemActive()) {
				colorEdited = false;
				Settings::Save();
				Particles::LookChanged();
			}
			ImGui::TextDisabled("Night and weather tint the puffs further, like the game's own blowing snow.");

			ImGui::SeparatorText("Status");
			const auto stats = Footprints::GetStats();
			const auto material = RE::MaterialIDToString(stats.lastMaterial);
			const char* ground = stats.ground == Footprints::Ground::kObject    ? "an object (no prints or puffs from the landscape)" :
			                     stats.ground == Footprints::Ground::kLandscape ? "the landscape" :
			                                                                      "unknown (interior)";
			ImGui::TextDisabled("Landscape: %.*s   Standing on: %s", static_cast<int>(material.size()), material.data(), ground);
			const auto puffs = Particles::GetStats();
			static constexpr const char* kStateNames[]{ "walk", "run", "sprint" };
			ImGui::TextDisabled("Speed: %.0f (%s)   learned walk %.0f / run %.0f / sprint %.0f", puffs.speed,
				puffs.lastState >= 0 ? kStateNames[puffs.lastState] : "no puff", puffs.stateSpeeds[0], puffs.stateSpeeds[1], puffs.stateSpeeds[2]);
			ImGui::SetItemTooltip("Puffs follow your real speed, blended between the speeds the game uses for\nyour walk, run and sprint (learned as you move). Sneaking makes no puffs.");
			ImGui::TextDisabled("Footprints placed: %u   Puffs alive: %d / %d", stats.placed, puffs.alive, Particles::kMaxAlive);

			ImGui::Separator();
			if (ImGui::Button("Restore defaults")) {
				Settings::ResetToDefaults();
				Settings::Save();
				Settings::ApplyLogLevel();
				Footprints::RefreshSurfaces();
				Particles::RefreshSurfaces();
				Particles::LookChanged();
			}
		}
	}

	void Register()
	{
		// The framework header caches its module handle at static-init time, which can run before the
		// framework's DLL is loaded; refresh it now that all SKSE plugins are loaded.
		menuFramework = GetModuleHandleW(L"SKSEMenuFramework");
		if (!menuFramework) {
			logger::info("SKSE Menu Framework not found; in-game menu disabled (INI still works)");
			return;
		}
		SKSEMenuFramework::SetSection("Simple Footprints");
		SKSEMenuFramework::AddSectionItem("Settings", Render);
		logger::info("Registered SKSE Menu Framework page");
	}
}
