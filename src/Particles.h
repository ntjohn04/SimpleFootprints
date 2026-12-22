#pragma once

#include "Settings.h"

// Footstep puffs (lab stage). A stripped vanilla ground-dust effect (tools/make_puff.py) is spawned at the foot on
// each step. Every look setting lives in a per-surface Profile that is written into the cached model the engine
// clones each puff from, so changes apply to the next puff without restarting the game.
namespace Particles
{
	struct Profile
	{
		bool  enabled{ true };
		int   count{ 3 };              // puffs per step (1-6)
		float speed{ 9.0f };           // units/s
		float speedVariation{ 4.0f };
		float upAngle{ 45.0f };        // degrees above the ground: 0 = skims along the ground, 90 = straight up
		float upVariation{ 15.0f };
		float spread{ 40.0f };         // degrees either side of straight behind
		float size{ 16.0f };           // initial radius
		float sizeVariation{ 3.0f };
		float life{ 2.5f };            // seconds
		float lifeVariation{ 0.3f };
		float hold{ 0.0f };            // fraction of life at full opacity before fading out (0 = fade from the start)
		float color[3]{ 0.45f, 0.42f, 0.39f };
		float opacity{ 0.8f };
		float yawJitter{ 15.0f };      // random degrees added to "behind" per puff
	};

	// Profiles indexed by Settings::Surface. Main thread only (menu and step handler).
	std::array<Profile, Settings::kSurfaceCount>& Profiles();
	Profile DefaultProfile(Settings::Surface a_surface);

	inline std::atomic<bool> enabled{ true };      // lab: puffs on steps
	inline std::atomic<bool> roundRobin{ true };   // cycle through several copies of each surface's model
	inline std::atomic<bool> applyEdits{ true };   // debug: write the profile into the model before each puff
	inline constexpr int     kMaxAlive = 8;

	void Load();  // from SimpleFootprints_Particles.ini
	void Save();

	// Main thread: a footstep at a_foot (foot bone) on landscape material a_material.
	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, RE::MATERIAL_ID a_material);
	// Debug button: one puff under the right foot using a_surface's profile.
	void PuffNow(Settings::Surface a_surface);

	// Debug controls (scale 2, never edited): narrows down why lab puffs don't show.
	enum class Control
	{
		Vanilla,      // Effects\ImpactEffects\ImpactArrowWood.nif from the game
		VanillaCopy,  // the same file, unchanged, at SimpleFootprints\vanilla_copy.nif
		StrippedRaw,      // our stripped model at SimpleFootprints\puff_raw.nif
		Preloaded,        // stripped, pre-loaded with BSModelDB::Demand first, not edited
		PreloadedEdited,  // stripped, pre-loaded and given the snow profile
	};
	void PuffControl(Control a_control);

	struct Stats
	{
		int         alive{ 0 };
		std::string lastCheck;  // what the most recent puff's clone actually got
	};
	Stats GetStats();
}
