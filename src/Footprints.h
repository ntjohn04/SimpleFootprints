#pragma once

#include "Settings.h"

namespace Footprints
{
	// Soft-ground surface for an engine material, or nullopt for hard/non-ground materials.
	std::optional<Settings::Surface> Classify(RE::MATERIAL_ID a_material);

	// Call from SKSEPluginLoad (the game's main thread) so the log can flag work done off it.
	void RecordMainThread();

	// Call at kDataLoaded: creates the in-memory texture set and listens for footsteps.
	void Install();

	// Rebuilds which materials take footprints from the surface settings. Main thread only.
	void RefreshSurfaces();

	// Debug: queues one print under the player's right foot on whatever surface is there.
	void PlaceTestPrint();

	// Debug: a print under the right foot plus one fMinSpacing straight ahead, to judge the spacing value.
	void PlaceSpacingPreview();
	// Removes every footprint currently in the world (main thread task).
	void ClearAll();

	struct Stats
	{
		std::uint32_t steps;    // player footstep events seen
		std::uint32_t placed;   // impacts the engine played (soft ground)
		std::uint32_t skipped;  // impacts the engine declined (hard ground or disabled surface)
		std::uint32_t spaced;   // steps skipped by the spacing rule
		RE::MATERIAL_ID lastMaterial;
		std::array<float, 2> lastStride{};  // distance between this and the previous step of each foot (L, R)
		std::array<float, 2> minStride{};   // smallest of the last 8 such distances
	};
	Stats GetStats();
}
