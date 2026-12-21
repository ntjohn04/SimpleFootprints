#pragma once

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
		inline constexpr float size = 14.0f;          // decal width/height in game units (~20 cm)
		inline constexpr float minStepInterval = 0.12f;  // seconds; ignores double-fired events of one foot
		inline constexpr bool  verboseLog = true;      // build 1: log every step for testing
	}

	inline std::atomic<bool>  enabled{ Defaults::enabled };
	inline std::atomic<float> size{ Defaults::size };
	inline std::atomic<float> minStepInterval{ Defaults::minStepInterval };
	inline std::atomic<bool>  verboseLog{ Defaults::verboseLog };
	inline std::array<std::atomic<bool>, kSurfaceCount> surfaceOn{};

	// Debug switches (menu only, not saved): isolate why a decal does not show.
	inline std::atomic<bool> debugVanillaTexture{ false };  // play a vanilla impact (its own decal) instead of ours
	inline std::atomic<int>  debugRotationMode{ 0 };        // 0 world, 1 foot bone rotation, 2 foot bone local rotation

	inline constexpr float kMinSize = 4.0f;
	inline constexpr float kMaxSize = 64.0f;

	inline bool IsOn(Surface a_surface) { return surfaceOn[static_cast<std::size_t>(a_surface)]; }

	void Load();
	void Save();
	void ResetToDefaults();  // does not save
	void ApplyLogLevel();
}
