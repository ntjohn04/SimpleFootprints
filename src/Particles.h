#pragma once

#include "Settings.h"

// Footstep puffs on snow and ash. A stripped vanilla ground-dust effect (tools/make_puff.py) is played like vanilla
// arrow dust: a particle-only impact at the foot, so the engine's own ground check under the foot decides the surface
// and objects such as bridges, trees and rocks (wood or stone material) get none. Which puff (walk, run, sprint)
// follows the player's real speed, blended between the speeds learned for each state.
namespace Particles
{
	inline constexpr int kMaxAlive = PuffData::kCopies;  // player puffs alive at once (one model copy each)

	// kDataLoaded: creates the impact forms and makes sure the puff files carry the colour settings.
	void Install();

	// Puff surface toggles changed (queues a main-thread task).
	void RefreshSurfaces();

	// Colour or strength changed: writes a fresh set of puff files (queued main-thread task; coalesces edits).
	void LookChanged();

	// Main thread: a planted foot (a_footNode is the foot bone's name) and a jump landing.
	void OnStep(RE::Actor* a_actor, const char* a_footNode);
	void OnLanding(RE::Actor* a_actor, const char* const (&a_footNodes)[2]);

	struct Stats
	{
		int                  alive{ 0 };
		float                speed{ 0.0f };         // horizontal speed at the last step, units/s
		std::array<float, 3> stateSpeeds{};         // learned walk, run, sprint speeds
		int                  lastState{ -1 };       // PuffData::kStates index of the last puff, -1 none (sneaking)
	};
	Stats GetStats();
}
