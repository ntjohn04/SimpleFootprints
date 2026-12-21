// In-game settings page via SKSE Menu Framework (optional: does nothing if it isn't installed).
// Kept in its own file because the framework header pulls in <windows.h>.
#include "UI.h"

#include "Footprints.h"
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

		void __stdcall Render()
		{
			Checkbox("Enabled", Settings::enabled);

			float size = Settings::size;
			if (ImGui::SliderFloat("Footprint size", &size, Settings::kMinSize, Settings::kMaxSize, "%.0f units")) {
				Settings::size = size;
			}
			if (ImGui::IsItemDeactivatedAfterEdit()) {
				Settings::Save();
			}

			ImGui::SeparatorText("Surfaces");
			for (std::size_t i = 0; i < Settings::kSurfaceCount; ++i) {
				if (Checkbox(Settings::kSurfaceInfo[i].label, Settings::surfaceOn[i])) {
					Footprints::RefreshSurfaces();
				}
				if (i % 4 != 3 && i + 1 < Settings::kSurfaceCount) {
					ImGui::SameLine(static_cast<float>((i % 4 + 1) * 110));
				}
			}
			ImGui::TextDisabled("Stone, wood, metal, ice, carpet and water never get footprints.");

			ImGui::SeparatorText("Debug");
			if (Checkbox("Verbose log", Settings::verboseLog)) {
				Settings::ApplyLogLevel();
			}
			bool vanillaTex = Settings::debugVanillaTexture;
			if (ImGui::Checkbox("Use vanilla decal texture", &vanillaTex)) {
				Settings::debugVanillaTexture = vanillaTex;
			}
			ImGui::SetItemTooltip("Test only: plays a vanilla impact (with its own decal) instead of the placeholder.");
			int rotation = Settings::debugRotationMode;
			ImGui::TextUnformatted("Print rotation:");
			ImGui::SameLine();
			bool rotChanged = ImGui::RadioButton("World", &rotation, 0);
			ImGui::SameLine();
			rotChanged |= ImGui::RadioButton("Foot bone", &rotation, 1);
			ImGui::SameLine();
			rotChanged |= ImGui::RadioButton("Foot bone (local)", &rotation, 2);
			if (rotChanged) {
				Settings::debugRotationMode = rotation;
			}
			ImGui::SetItemTooltip("Test only: which rotation makes the yellow arrow point where you walk?");
			if (ImGui::Button("Place test print now")) {
				Footprints::PlaceTestPrint();
			}
			ImGui::SetItemTooltip("Stamps one print under your right foot on any surface (appears when the menu closes).");

			const auto stats = Footprints::GetStats();
			ImGui::TextDisabled("Steps: %u   Footprints: %u   Skipped: %u", stats.steps, stats.placed, stats.skipped);
			const auto material = RE::MaterialIDToString(stats.lastMaterial);
			ImGui::TextDisabled("Ground under player: %.*s (%s)", static_cast<int>(material.size()), material.data(),
				Footprints::Classify(stats.lastMaterial) ? "soft" : "hard");

			ImGui::Separator();
			if (ImGui::Button("Restore defaults")) {
				Settings::ResetToDefaults();
				Settings::Save();
				Settings::ApplyLogLevel();
				Footprints::RefreshSurfaces();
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
