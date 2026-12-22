#pragma once

#include "Settings.h"

namespace Footprints
{
	// Soft-ground surface for an engine material, or nullopt for hard/non-ground materials.
	std::optional<Settings::Surface> Classify(RE::MATERIAL_ID a_material);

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

	// For the menu's status section.
	struct Stats
	{
		std::uint32_t   placed;        // the player's footprints placed
		std::uint32_t   npcPlaced;     // NPC and creature footprints placed
		RE::MATERIAL_ID lastMaterial;  // landscape material under the player's last step (exteriors)
		Ground          ground;        // what the player's last step stood on
	};
	Stats GetStats();
}
