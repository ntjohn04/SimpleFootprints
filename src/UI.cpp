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
			ImGui::SameLine();
			if (ImGui::Button("Clear footprints")) {
				Footprints::ClearAll();
			}
			ImGui::SetItemTooltip("Removes every footprint currently in the world (when the menu closes).");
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

			ImGui::SeparatorText("Puff lab (temporary)");
			{
				bool on = Particles::enabled;
				if (ImGui::Checkbox("Puffs on steps", &on)) {
					Particles::enabled = on;
				}
				ImGui::SameLine();
				bool labSave = false;  // method, orientation, tilt and aim are saved with the profiles
				float aim = Particles::aimOffset;
				ImGui::SetNextItemWidth(160.0f);
				if (ImGui::SliderFloat("Aim offset", &aim, -180.0f, 180.0f, "%.0f deg")) {
					Particles::aimOffset = aim;
				}
				labSave |= ImGui::IsItemDeactivatedAfterEdit();
				ImGui::SetItemTooltip("Turns every puff. If puffs don't go straight behind you, find the value that fixes it\nand tell me (0 = my calculation).");

				// How puffs are spawned.
				static constexpr const char* kMethods[]{ "Impact (engine route)", "Direct" };
				static constexpr const char* kOrients[]{ "Surface normal", "Projectile vector", "Reflected" };
				const auto Pick = [](const char* a_label, const char* const* a_names, int a_count, int a_current, float a_width) {
					int chosen = a_current;
					ImGui::SetNextItemWidth(a_width);
					if (ImGui::BeginCombo(a_label, a_names[a_current])) {
						for (int i = 0; i < a_count; ++i) {
							if (ImGui::Selectable(a_names[i], i == a_current)) {
								chosen = i;
							}
						}
						ImGui::EndCombo();
					}
					return chosen;
				};
				const int method = Pick("Method", kMethods, 2, static_cast<int>(Particles::method.load()), 180.0f);
				labSave |= method != static_cast<int>(Particles::method.load());
				Particles::method = static_cast<Particles::Method>(method);
				ImGui::SetItemTooltip("Impact: plays the puff like the game plays arrow dust.\nDirect: the earlier spawn call.");
				if (Particles::method == Particles::Method::Impact) {
					ImGui::SameLine();
					const int orient = Pick("Orientation", kOrients, 3, Particles::orientation.load(), 150.0f);
					labSave |= orient != Particles::orientation.load();
					Particles::orientation = orient;
					ImGui::SetItemTooltip("How the engine turns the impact's puff. Projectile vector follows the pick ray,\nwhich leans backwards by Back tilt.");
					ImGui::SameLine();
					float tilt = Particles::backTilt;
					ImGui::SetNextItemWidth(120.0f);
					if (ImGui::SliderFloat("Back tilt", &tilt, 0.0f, 2.0f, "%.2f")) {
						Particles::backTilt = tilt;
					}
					labSave |= ImGui::IsItemDeactivatedAfterEdit();
				}
				if (labSave) {
					Particles::Save();
				}

				static bool followGround = true;
				static int  surfaceIndex = 0;
				if (followGround) {
					if (const auto ground = Footprints::Classify(stats.lastMaterial)) {
						surfaceIndex = static_cast<int>(*ground);
					}
				}
				ImGui::SetNextItemWidth(140.0f);
				if (ImGui::BeginCombo("Editing", Settings::kSurfaceInfo[surfaceIndex].label)) {
					for (int i = 0; i < static_cast<int>(Settings::kSurfaceCount); ++i) {
						if (ImGui::Selectable(Settings::kSurfaceInfo[i].label, i == surfaceIndex)) {
							surfaceIndex = i;
							followGround = false;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SameLine();
				ImGui::Checkbox("Follow ground", &followGround);

				auto& p = Particles::Profiles()[surfaceIndex];
				bool  changed = false;
				bool  released = false;
				const auto track = [&](bool a_edit) {
					changed |= a_edit;
					released |= ImGui::IsItemDeactivatedAfterEdit();
				};
				track(ImGui::Checkbox("Puffs on this surface", &p.enabled));
				// Two sliders (min, max) on one row; dragging one past the other pushes it along.
				const auto range = [&](const char* a_label, auto& a_min, auto& a_max, auto a_lo, auto a_hi, const char* a_format) {
					ImGui::PushID(a_label);
					const float width = (ImGui::CalcItemWidth() - 8.0f) * 0.5f;
					ImGui::SetNextItemWidth(width);
					bool edited = false;
					if constexpr (std::is_same_v<std::remove_cvref_t<decltype(a_min)>, int>) {
						edited = ImGui::SliderInt("##min", &a_min, a_lo, a_hi, a_format);
					} else {
						edited = ImGui::SliderFloat("##min", &a_min, a_lo, a_hi, a_format);
					}
					released |= ImGui::IsItemDeactivatedAfterEdit();
					if (edited && a_min > a_max) {
						a_max = a_min;
					}
					ImGui::SameLine(0.0f, 8.0f);
					ImGui::SetNextItemWidth(width);
					bool editedMax = false;
					if constexpr (std::is_same_v<std::remove_cvref_t<decltype(a_max)>, int>) {
						editedMax = ImGui::SliderInt("##max", &a_max, a_lo, a_hi, a_format);
					} else {
						editedMax = ImGui::SliderFloat("##max", &a_max, a_lo, a_hi, a_format);
					}
					released |= ImGui::IsItemDeactivatedAfterEdit();
					if (editedMax && a_max < a_min) {
						a_min = a_max;
					}
					ImGui::SameLine();
					ImGui::TextUnformatted(a_label);
					ImGui::PopID();
					changed |= edited || editedMax;
				};
				ImGui::TextDisabled("Ranges are min | max. Ctrl+click a slider to type a value.");
				range("Count", p.countMin, p.countMax, 1, 6, "%d");
				ImGui::SetItemTooltip("Particles per puff, picked per step.");
				range("Speed", p.speed.min, p.speed.max, 0.0f, 150.0f, "%.1f");
				range("Up angle", p.upAngle.min, p.upAngle.max, 0.0f, 90.0f, "%.0f deg");
				ImGui::SetItemTooltip("0 = skims along the ground, 90 = straight up.");
				track(ImGui::SliderFloat("Spread", &p.spread, 0.0f, 180.0f, "%.0f deg"));
				ImGui::SetItemTooltip("Degrees either side of straight behind you. 180 = all around.");
				track(ImGui::SliderFloat("Yaw jitter", &p.yawJitter, 0.0f, 60.0f, "%.0f deg"));
				ImGui::SetItemTooltip("Random turn of the whole puff per step.");
				range("Size", p.size.min, p.size.max, 2.0f, 150.0f, "%.1f");
				range("Life", p.life.min, p.life.max, 0.2f, 6.0f, "%.2f s");
				track(ImGui::SliderFloat("Hold", &p.hold, 0.0f, 0.9f, "%.2f"));
				ImGui::SetItemTooltip("Part of the life spent fully visible before fading out.\n0 = starts fading immediately.");
				{
					// The framework's ColorEdit3 wrapper passes col[3] by value instead of the
					// pointer and crashes; ColorEdit4 is wrapped correctly. Alpha is hidden
					// because opacity has its own slider.
					float rgba[4]{ p.color[0], p.color[1], p.color[2], 1.0f };
					const bool changed = ImGui::ColorEdit4("Color", rgba, ImGuiColorEditFlags_NoAlpha);
					if (changed) {
						p.color[0] = rgba[0];
						p.color[1] = rgba[1];
						p.color[2] = rgba[2];
					}
					track(changed);
				}
				range("Opacity", p.opacity.min, p.opacity.max, 0.05f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("Picked per step.");
				track(ImGui::SliderFloat("Lighting", &p.lighting, 0.0f, 1.0f, "%.2f"));
				ImGui::SetItemTooltip("How much sun, moon and ambient light tint the puff, like the game's blowing snow and fog.\n1 = fully lit (darker and bluer at night), 0 = unlit (same brightness day and night).");

				if (ImGui::Button("Puff now")) {
					Particles::PuffNow(static_cast<Settings::Surface>(surfaceIndex));
				}
				ImGui::SetItemTooltip("Plays this surface's puff under your right foot when the menu closes.");
				ImGui::SameLine();
				if (ImGui::Button("Reset surface")) {
					p = Particles::DefaultProfile(static_cast<Settings::Surface>(surfaceIndex));
					released = true;
				}
				ImGui::SameLine();
				if (ImGui::Button("Copy to all surfaces")) {
					for (auto& other : Particles::Profiles()) {
						other = p;
					}
					released = true;
				}
				// Checkboxes, colour edits and buttons save immediately; sliders save when released.
				if (released || (changed && !ImGui::IsAnyItemActive())) {
					Particles::Save();
				}

				const auto puffs = Particles::GetStats();
				ImGui::TextDisabled("Puffs alive: %d / %d   Last puff: %s", puffs.alive, Particles::kMaxAlive, puffs.lastCheck.c_str());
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
