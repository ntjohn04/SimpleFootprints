#pragma once

// Who besides the player leaves prints, and how: one profile per vanilla skeleton (so modded races and creatures that
// reuse a vanilla skeleton are covered too). Anything without a profile leaves nothing.
namespace Creatures
{
	enum class Shape : std::uint8_t
	{
		kHumanoid,  // boots or barefoot, by what's worn on the feet
		kFootwear,  // always the boot print (draugr)
		kBarefoot,  // always the barefoot print (trolls, enlarged)
		kHorseHoof,
		kClovenHoof,
		kPaw,
		kBirdClaw,
		kTotal
	};
	inline constexpr std::size_t kCreatureShapeCount = 4;  // kHorseHoof .. kBirdClaw: square textures
	inline constexpr const char* kCreatureShapeFiles[kCreatureShapeCount]{ "horse_hoof", "cloven_hoof", "paw", "bird_claw" };

	// Which footstep events count, and which foot they mean.
	enum class Tags : std::uint8_t
	{
		kLeftRight,  // FootLeft / FootRight name the foot (humanoids)
		kFront,      // FootFront only (four legs: the hind foot lands in the front print); the lower front foot
		kAny,        // any footstep; the lower of the two feet (creatures whose tags don't say which foot)
	};

	enum class Puff : std::uint8_t
	{
		kNone,
		kSmall,  // always the low-end variant
		kFull,   // either variant
	};

	struct Profile
	{
		const char* skeleton;  // lowercase fragment of the race's skeleton path
		Shape       shape;
		float       size;      // print length relative to the player's setting (height 1, scale 1)
		const char* feet[2];   // left, right foot bones (front feet for four legs)
		Tags        tags;
		Puff        puff;
		bool        flagSpeed; // puff state from the actor's walk/run/sprint flags (creatures), else as humans
	};

	// The actor's profile, or nullptr. Thread-safe (cached per race).
	const Profile* Find(RE::Actor* a_actor);

	// Print size multiplier for this actor (profile size x race height x scale). Main thread.
	float SizeOf(RE::Actor* a_actor, const Profile& a_profile);

	// The profile humans and humanoid NPC races use (also the fallback for ActorTypeNPC races on other skeletons).
	const Profile& Humanoid();
}
