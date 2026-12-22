#pragma once

#include "Settings.h"

namespace Footprints
{
	// Soft-ground surface for an engine material, or nullopt for hard/non-ground materials.
	std::optional<Settings::Surface> Classify(RE::MATERIAL_ID a_material);

	// Call from SKSEPluginLoad (the game's main thread) so the log can flag work done off it.
	void RecordMainThread();

	// Call at kDataLoaded: creates the in-memory texture sets and impacts and listens for footsteps.
	void Install();

	// Rebuilds which materials take footprints from the surface settings (queues a main-thread task).
	void RefreshSurfaces();

	enum class Ground : std::uint8_t
	{
		kUnknown,    // interior, or no step yet
		kLandscape,
		kObject,     // bridge, rock, tree, ... (well above the landscape)
	};

	struct Stats
	{
		std::uint32_t   steps;         // player footstep events seen
		std::uint32_t   placed;        // footprints the engine placed (soft ground)
		std::uint32_t   skipped;       // impacts the engine declined (hard ground or disabled surface)
		std::uint32_t   spaced;        // steps skipped by the spacing rule
		RE::MATERIAL_ID lastMaterial;  // landscape material under the last step (exteriors)
		Ground          ground;        // what the last step stood on
		std::uint32_t   npcPlaced;     // NPC footprints placed
	};
	Stats GetStats();
}
