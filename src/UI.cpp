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

		void __stdcall Render()
		{
			Checkbox("Enabled", Settings::enabled);

			float size = Settings::size;
			if (ImGui::SliderFloat("Footprint length", &size, Settings::kMinSize, Settings::kMaxSize, "%.0f units")) {
				Settings::size = size;
			}
			if (ImGui::IsItemDeactivatedAfterEdit()) {
				Settings::Save();
			}

			float spacing = Settings::minSpacing;
			if (ImGui::SliderFloat("Minimum spacing", &spacing, 0.0f, Settings::kMaxSpacing, "%.0f units")) {
				Settings::minSpacing = spacing;
			}
			if (ImGui::IsItemDeactivatedAfterEdit()) {
				Settings::Save();
			}
			ImGui::SetItemTooltip("No new print if that foot's last print is closer than this\n(shuffling, turning in place).");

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

			ImGui::SeparatorText("Debug (temporary)");
			if (Checkbox("Verbose log", Settings::verboseLog)) {
				Settings::ApplyLogLevel();
			}
			if (ImGui::Button("Place test print now")) {
				Footprints::PlaceTestPrint();
			}
			ImGui::SetItemTooltip("Stamps one print under your right foot on any surface (appears when the menu closes).");
			ImGui::SameLine();
			if (ImGui::Button("Preview spacing")) {
				Footprints::PlaceSpacingPreview();
			}
			ImGui::SetItemTooltip("Stamps a print under your right foot and another 'Minimum spacing' straight ahead.");

			const auto stats = Footprints::GetStats();
			ImGui::TextDisabled("Same-foot step distance   last: L %.0f  R %.0f   smallest of last 8: L %.0f  R %.0f",
				stats.lastStride[0], stats.lastStride[1], stats.minStride[0], stats.minStride[1]);
			ImGui::SetItemTooltip("Walk, sneak, turn in place and watch these. Pick a spacing\nbelow real strides but above shuffles.");
			ImGui::TextDisabled("Steps: %u   Footprints: %u   Hard ground: %u   Spaced out: %u", stats.steps, stats.placed,
				stats.skipped, stats.spaced);
			const auto material = RE::MaterialIDToString(stats.lastMaterial);
			ImGui::TextDisabled("Landscape under player: %.*s (%s)", static_cast<int>(material.size()), material.data(),
				Footprints::Classify(stats.lastMaterial) ? "soft" : "hard / none");

			ImGui::SeparatorText("Particle lab (temporary)");
			{
				static bool matchGround = true;
				ImGui::Checkbox("Only candidates for current ground", &matchGround);
				const auto& candidates = Particles::Candidates();
				const int   current = Particles::selected;
				const char* preview = current >= 0 && current < static_cast<int>(candidates.size()) ? candidates[current].label.c_str() : "(none)";
				ImGui::SetNextItemWidth(-1.0f);
				if (ImGui::BeginCombo("##particle", preview)) {
					for (int i = 0; i < static_cast<int>(candidates.size()); ++i) {
						const auto& c = candidates[i];
						if (matchGround && std::ranges::find(c.materials, stats.lastMaterial) == c.materials.end()) {
							continue;
						}
						if (ImGui::Selectable(c.label.c_str(), i == current)) {
							Particles::selected = i;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::TextDisabled("%zu candidates found (see log for the full list)", candidates.size());

				float scale = Particles::scale;
				if (ImGui::SliderFloat("Scale", &scale, 0.05f, 2.0f, "%.2f")) {
					Particles::scale = scale;
				}
				float lifetime = Particles::lifetime;
				if (ImGui::SliderFloat("Lifetime", &lifetime, 0.2f, 6.0f, "%.1f s")) {
					Particles::lifetime = lifetime;
				}
				if (ImGui::Button("Play under my foot")) {
					Particles::PlaySelectedUnderPlayer();
				}
				ImGui::SetItemTooltip("Plays when the menu closes.");
				ImGui::SameLine();
				bool every = Particles::everyStep;
				if (ImGui::Checkbox("Play on every step", &every)) {
					Particles::everyStep = every;
				}
				ImGui::SetItemTooltip("Walk around with the selected particle (any ground).");
			}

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
