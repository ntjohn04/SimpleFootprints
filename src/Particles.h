#pragma once

#include "Settings.h"

// Footstep puffs on snow and ash. A stripped vanilla ground-dust effect (tools/make_puff.py) is played like vanilla
// arrow dust: a particle-only impact at the foot, so the engine's own ground check under the foot decides the surface
// and objects such as bridges, trees and rocks (wood or stone material) get none. Which puff (walk, run, sprint)
// follows the player's real speed, blended between the speeds learned for each state; creatures use their own
// walk/run/sprint flags.
namespace Particles
{
	inline constexpr int kMaxAlive = 20;     // player puffs alive at once
	inline constexpr int kMaxAliveNpc = 20;  // all NPC puffs alive at once (their own budget)

	// kDataLoaded: creates the impact forms.
	void Install();

	// Puff surface toggles changed (queues a main-thread task).
	void RefreshSurfaces();

	// Main thread: a planted foot (a_footNode is the foot bone's name) and a jump landing. NPCs use the speeds learned
	// from the player and their own budget.
	// a_small: always the low-end variant (bare feet, medium creatures). a_flagSpeed: walk/run/sprint straight from
	// the actor's flags (creatures move at their own speeds).
	void OnStep(RE::Actor* a_actor, const char* a_footNode, bool a_small, bool a_flagSpeed);
	void OnLanding(RE::Actor* a_actor, const char* const (&a_footNodes)[2]);

	struct Stats
	{
		int                  alive{ 0 };
		int                  npcAlive{ 0 };
		float                speed{ 0.0f };         // horizontal speed at the last step, units/s
		std::array<float, 3> stateSpeeds{};         // learned walk, run, sprint speeds
		int                  lastState{ -1 };       // PuffData::kStates index of the last puff, -1 none (sneaking)
	};
	Stats GetStats();
}
