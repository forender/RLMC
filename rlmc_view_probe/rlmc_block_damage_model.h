#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace rlmc::block_damage
{
    // Minecraft hardness is captured from BlockState.getDestroySpeed(). Bedrock and other
    // unbreakable states report a negative value and stay immune to RL-car impacts.
    inline bool IsBreakable(float destroySpeed)
    {
        return std::isfinite(destroySpeed) && destroySpeed >= 0.0f;
    }

    // First-pass HP mapped to Minecraft's normal block-breaking hardness scale. Examples:
    // dirt (0.5) = 15 HP, logs (2) = 60 HP, obsidian (50) = 1500 HP.
    inline float InitialHitPoints(float destroySpeed)
    {
        if (!IsBreakable(destroySpeed)) return std::numeric_limits<float>::infinity();
        return std::clamp(destroySpeed * 30.0f, 1.0f, 1.0e7f);
    }

    // Damage is proportional to the car's impact speed in RL units/s. At 300 speed the
    // impact deals 15 HP (normally enough for dirt); a 1500-speed hit deals 75 HP (enough
    // for ordinary logs but nowhere near enough for obsidian).
    inline constexpr float kCarDamageMultiplier = 0.05f;
    inline constexpr float kBallDamageMultiplier = 0.04f; // Slightly less damage than the car.

    inline float DamageForSpeed(float speed, float multiplier = kCarDamageMultiplier)
    {
        if (!std::isfinite(speed) || speed <= 0.0f || !std::isfinite(multiplier) || multiplier <= 0.0f)
            return 0.0f;
        return std::clamp(speed * multiplier, 0.0f, 1.0e6f);
    }

    inline float BallDamageForSpeed(float speed)
    {
        return DamageForSpeed(speed, kBallDamageMultiplier);
    }

    inline float RemainingHitPoints(float currentHitPoints, float damage)
    {
        if (!std::isfinite(currentHitPoints)) return currentHitPoints;
        if (!std::isfinite(damage) || damage <= 0.0f) return currentHitPoints;
        return (std::max)(0.0f, currentHitPoints - damage);
    }

    inline bool BreaksOnHit(float destroySpeed, float currentHitPoints, float speed)
    {
        if (!IsBreakable(destroySpeed) || !std::isfinite(currentHitPoints)) return false;
        return DamageForSpeed(speed) >= currentHitPoints;
    }
}
