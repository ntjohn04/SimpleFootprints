#pragma once

#include "PuffData.h"

namespace Settings
{
	// Soft ground that takes a footprint. Every other engine material (stone, wood, metal, ice, carpet,
	// water, ...) is treated as hard and never gets one. Order matches kSurfaceInfo.
	enum class Surface : std::uint8_t
	{
		Snow,
		Mud,
		Dirt,
		Sand,
		Gravel,
		Grass,
		Ash,
		kTotal
	};
	inline constexpr std::size_t kSurfaceCount = static_cast<std::size_t>(Surface::kTotal);

	struct SurfaceInfo
	{
		const char* iniKey;
		const char* label;
		bool        defaultOn;
	};
	inline constexpr std::array<SurfaceInfo, kSurfaceCount> kSurfaceInfo{ {
		{ "bSnow", "Snow", true },
		{ "bMud", "Mud", true },
		{ "bDirt", "Dirt", true },
		{ "bSand", "Sand", true },
		{ "bGravel", "Gravel", true },
		{ "bGrass", "Grass", true },
		{ "bAsh", "Ash", true },
	} };

	namespace Defaults
	{
		inline constexpr bool  enabled = true;
		inline constexpr float size = 24.0f;          // decal length in game units (the print itself is ~85% of it)
		inline constexpr float minStepInterval = 0.12f;  // seconds; ignores double-fired events of one foot
		inline constexpr float minSpacing = 30.0f;       // game units between two prints of the same foot
		inline constexpr bool  verboseLog = false;     // log every step (INI only, for troubleshooting)
		inline constexpr bool  landingPuff = true;
		inline constexpr bool  npcFootprints = true;  // prints and puffs for nearby humanoid NPCs
	}

	inline std::atomic<bool>  enabled{ Defaults::enabled };
	inline std::atomic<float> size{ Defaults::size };
	inline std::atomic<float> minStepInterval{ Defaults::minStepInterval };
	inline std::atomic<float> minSpacing{ Defaults::minSpacing };
	inline std::atomic<bool>  verboseLog{ Defaults::verboseLog };
	inline std::array<std::atomic<bool>, kSurfaceCount> surfaceOn{};

	// Footstep puffs (snow and ash only; order of PuffData::kSurfaces). Their look is baked by tools/make_puff.py.
	inline constexpr std::size_t kPuffSurfaceCount = std::size(PuffData::kSurfaces);
	inline constexpr const char* kPuffSurfaceLabels[kPuffSurfaceCount]{ "Snow", "Ash" };
	inline std::array<std::atomic<bool>, kPuffSurfaceCount> puffOn{};
	inline std::atomic<bool>                                landingPuff{ Defaults::landingPuff };
	inline std::atomic<bool>                                npcFootprints{ Defaults::npcFootprints };

	inline constexpr float kMinSize = 4.0f;
	inline constexpr float kMaxSize = 64.0f;
	inline constexpr float kMaxSpacing = 60.0f;

	inline bool IsOn(Surface a_surface) { return surfaceOn[static_cast<std::size_t>(a_surface)]; }

	void Load();
	void Save();
	void ResetToDefaults();  // does not save
	void ApplyLogLevel();
}
