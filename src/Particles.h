#pragma once

#include "Settings.h"

// Footstep puffs (lab stage). A stripped vanilla ground-dust effect (tools/make_puff.py) is spawned at the foot on
// each step. Every look setting lives in a per-surface Profile; the lab writes each changed profile into a fresh
// copy of the model (Meshes/SimpleFootprints/lab), so changes apply to the next puff without restarting the game.
namespace Particles
{
	// A value picked evenly between min and max. Per particle for speed, up angle, size and life (the engine's
	// centre +- variation); per puff (step) for count and opacity, which the lab spreads over the model copies.
	struct Range
	{
		float min{ 0.0f };
		float max{ 0.0f };

		float Mid() const { return 0.5f * (min + max); }
		float Half() const { return 0.5f * (max - min); }
		bool  operator==(const Range&) const = default;
	};

	struct Profile
	{
		bool  enabled{ true };
		int   countMin{ 1 };                 // particles per puff (1-6)
		int   countMax{ 3 };
		Range speed{ 5.0f, 13.0f };          // units/s
		Range upAngle{ 30.0f, 60.0f };       // degrees above the ground: 0 = skims along the ground, 90 = straight up
		float spread{ 40.0f };               // degrees either side of straight behind
		Range size{ 13.0f, 19.0f };          // initial radius
		Range life{ 2.2f, 2.8f };            // seconds
		float hold{ 0.0f };                  // fraction of life at full opacity before fading out (0 = fade from the start)
		float color[3]{ 0.45f, 0.42f, 0.39f };
		Range opacity{ 0.8f, 0.8f };
		float lighting{ 1.0f };              // how much scene light (sun, moon, ambient) tints the puff: 0 = unlit
		float yawJitter{ 15.0f };            // random degrees added to "behind" per puff

		bool operator==(const Profile&) const = default;
	};

	// Profiles indexed by Settings::Surface. Main thread only (menu and step handler).
	std::array<Profile, Settings::kSurfaceCount>& Profiles();
	Profile DefaultProfile(Settings::Surface a_surface);

	inline std::atomic<bool> enabled{ true };      // lab: puffs on steps
	// Lab: how puffs are spawned. Impact = a particle-only impact form played at the foot (the engine's own route, as
	// arrow dust); Direct = TESObjectCELL::PlaceParticleEffect.
	enum class Method
	{
		Impact,
		Direct,
	};
	inline std::atomic<Method> method{ Method::Impact };
	inline std::atomic<int>    orientation{ 0 };     // impact: 0 surface normal, 1 projectile vector, 2 reflected
	inline std::atomic<float>  backTilt{ 0.5f };     // impact: how far the pick ray leans towards "behind"
	inline std::atomic<float> aimOffset{ 0.0f };  // lab: degrees added to "behind", in case the engine's rotation differs
	inline constexpr int     kMaxAlive = 20;  // player puffs alive at once (each profile is written as this many copies)

	void Load();  // from SimpleFootprints_Particles.ini
	void Save();

	// Main thread: a footstep at a_foot (foot bone) on landscape material a_material.
	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, const char* a_footNode, RE::MATERIAL_ID a_material);
	// Debug button: one puff under the right foot using a_surface's profile.
	void PuffNow(Settings::Surface a_surface);

	struct Stats
	{
		int         alive{ 0 };
		std::string lastCheck;  // whether the most recent puff got its model
	};
	Stats GetStats();
}
