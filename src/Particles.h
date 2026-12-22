#pragma once

// Particle lab (temporary): discovers the particle models vanilla impacts use on soft ground and lets the
// player try them under their feet at any scale, to pick the footstep particles.
namespace Particles
{
	struct Candidate
	{
		std::string                  model;      // relative to Data\Meshes\, as impacts store it
		std::vector<RE::MATERIAL_ID> materials;  // soft materials vanilla uses it for
		std::uint32_t                uses{ 0 };  // how many vanilla impact-set entries use it
		std::string                  label;      // for the menu
	};

	// Call at kDataLoaded: scans every vanilla impact data set and logs the candidates.
	void Discover();
	const std::vector<Candidate>& Candidates();

	// Lab state (menu only, not saved).
	inline std::atomic<int>   selected{ -1 };
	inline std::atomic<float> scale{ 0.5f };
	inline std::atomic<float> lifetime{ 2.0f };
	inline std::atomic<bool>  everyStep{ false };

	// Main thread: called for every player footstep with the foot bone position and landscape material.
	void OnStep(RE::Actor* a_actor, const RE::NiPoint3& a_foot, RE::MATERIAL_ID a_landMaterial);

	// Debug button: plays the selected candidate under the player's right foot.
	void PlaySelectedUnderPlayer();
}
