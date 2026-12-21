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

	// Debug: queues one print under the player's right foot on whatever surface is there.
	void PlaceTestPrint();

	struct Stats
	{
		std::uint32_t steps;    // player footstep events seen
		std::uint32_t placed;   // decals the decal manager accepted
		std::uint32_t skipped;  // steps on hard ground or disabled surfaces
		RE::MATERIAL_ID lastMaterial;
	};
	Stats GetStats();
}
