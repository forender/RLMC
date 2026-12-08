#pragma once

#include "TriangleMeshCollision.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>

namespace rlmc::minecraft_combat
{
    using rlmc::triangle_mesh_collision::Point3;
    using rlmc::triangle_mesh_collision::Triangle;

    inline Point3 MapMinecraftPositionToRocketLeague(Point3 p, float scale, float renderLift)
    {
        return {(p.x - 0.5f) * scale,
                (p.z - 0.5f) * scale,
                (p.y + 63.0f) * scale + renderLift};
    }

    inline Point3 MapMinecraftDirectionToRocketLeague(Point3 d)
    {
        Point3 mapped{d.x, d.z, d.y};
        Point3 normalized{};
        if (!rlmc::triangle_mesh_collision::Normalize(mapped, normalized)) return {0.0f, 1.0f, 0.0f};
        return normalized;
    }

    // Slab intersection. direction must be normalized, so hitDistance is in RL units.
    inline bool RayAabb(Point3 origin, Point3 direction, Point3 minimum, Point3 maximum,
                        float maxDistance, float& hitDistance)
    {
        if (!rlmc::triangle_mesh_collision::IsFinite(origin) ||
            !rlmc::triangle_mesh_collision::IsFinite(direction) ||
            !rlmc::triangle_mesh_collision::IsFinite(minimum) ||
            !rlmc::triangle_mesh_collision::IsFinite(maximum) ||
            !std::isfinite(maxDistance) || maxDistance < 0.0f) return false;

        float nearT = 0.0f;
        float farT = maxDistance;
        const float o[3]{origin.x, origin.y, origin.z};
        const float d[3]{direction.x, direction.y, direction.z};
        const float lo[3]{minimum.x, minimum.y, minimum.z};
        const float hi[3]{maximum.x, maximum.y, maximum.z};
        for (int axis = 0; axis < 3; ++axis)
        {
            if (std::fabs(d[axis]) < 1.0e-7f)
            {
                if (o[axis] < lo[axis] || o[axis] > hi[axis]) return false;
                continue;
            }
            float a = (lo[axis] - o[axis]) / d[axis];
            float b = (hi[axis] - o[axis]) / d[axis];
            if (a > b) std::swap(a, b);
            nearT = (std::max)(nearT, a);
            farT = (std::min)(farT, b);
            if (nearT > farT) return false;
        }
        hitDistance = nearT;
        return nearT <= maxDistance && farT >= 0.0f;
    }

    inline bool RaySphere(Point3 origin, Point3 direction, Point3 center, float radius,
                          float maxDistance, float& hitDistance)
    {
        if (!rlmc::triangle_mesh_collision::IsFinite(origin) ||
            !rlmc::triangle_mesh_collision::IsFinite(direction) ||
            !rlmc::triangle_mesh_collision::IsFinite(center) ||
            !std::isfinite(radius) || radius < 0.0f || !std::isfinite(maxDistance) || maxDistance < 0.0f)
            return false;
        const Point3 offset = rlmc::triangle_mesh_collision::Subtract(origin, center);
        const float b = rlmc::triangle_mesh_collision::Dot(offset, direction);
        const float c = rlmc::triangle_mesh_collision::Dot(offset, offset) - radius * radius;
        const float discriminant = b * b - c;
        if (discriminant < 0.0f) return false;
        const float root = std::sqrt(discriminant);
        float t = -b - root;
        if (t < 0.0f) t = -b + root;
        if (t < 0.0f || t > maxDistance) return false;
        hitDistance = t;
        return std::isfinite(t);
    }

    // Finite segment helpers used by Minecraft arrows. The returned fraction is in [0,1]
    // along the segment, so targets are processed in their actual nearest-hit order.
    inline bool SegmentSphere(Point3 from, Point3 to, Point3 center, float radius,
                              float& fraction, float& hitDistance)
    {
        using namespace rlmc::triangle_mesh_collision;
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(center) ||
            !std::isfinite(radius) || radius < 0.0f) return false;
        const Point3 delta = Subtract(to, from);
        const float length = std::sqrt(LengthSquared(delta));
        if (!std::isfinite(length) || length <= 1.0e-6f) return false;
        Point3 direction{};
        if (!Normalize(delta, direction)) return false;
        if (!RaySphere(from, direction, center, radius, length, hitDistance)) return false;
        fraction = std::clamp(hitDistance / length, 0.0f, 1.0f);
        return std::isfinite(fraction);
    }

    inline bool SegmentAabb(Point3 from, Point3 to, Point3 minimum, Point3 maximum,
                            float& fraction, float& hitDistance)
    {
        using namespace rlmc::triangle_mesh_collision;
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(minimum) || !IsFinite(maximum)) return false;
        const Point3 delta = Subtract(to, from);
        const float length = std::sqrt(LengthSquared(delta));
        if (!std::isfinite(length) || length <= 1.0e-6f) return false;
        Point3 direction{};
        if (!Normalize(delta, direction)) return false;
        if (!RayAabb(from, direction, minimum, maximum, length, hitDistance)) return false;
        fraction = std::clamp(hitDistance / length, 0.0f, 1.0f);
        return std::isfinite(fraction);
    }

    // Möller–Trumbore segment/triangle intersection. The open-end exclusion prevents the
    // source block (e.g. the TNT block itself) or target surface from counting as cover.
    inline bool SegmentIntersectsTriangle(Point3 from, Point3 to, const Triangle& triangle,
                                          float minSegmentT = 0.015f, float maxSegmentT = 0.985f)
    {
        using namespace rlmc::triangle_mesh_collision;
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(triangle.a) ||
            !IsFinite(triangle.b) || !IsFinite(triangle.c)) return false;
        const Point3 direction = Subtract(to, from);
        const Point3 edge1 = Subtract(triangle.b, triangle.a);
        const Point3 edge2 = Subtract(triangle.c, triangle.a);
        const Point3 p = Cross(direction, edge2);
        const float determinant = Dot(edge1, p);
        if (std::fabs(determinant) < 1.0e-7f) return false;
        const float invDet = 1.0f / determinant;
        const Point3 tvec = Subtract(from, triangle.a);
        const float u = Dot(tvec, p) * invDet;
        if (u < 0.0f || u > 1.0f) return false;
        const Point3 q = Cross(tvec, edge1);
        const float v = Dot(direction, q) * invDet;
        if (v < 0.0f || u + v > 1.0f) return false;
        const float t = Dot(edge2, q) * invDet;
        return t >= minSegmentT && t <= maxSegmentT;
    }

    // Minecraft's armor formula for a full iron set (15 armor points, 0 toughness).
    inline float DamageAfterIronArmor(float incomingDamage)
    {
        if (!std::isfinite(incomingDamage) || incomingDamage <= 0.0f) return 0.0f;
        const float armor = 15.0f;
        const float toughness = 0.0f;
        const float effectiveArmor = (std::max)(armor / 5.0f,
            armor - incomingDamage / (2.0f + toughness / 4.0f));
        const float protection = (std::min)(20.0f, (std::max)(0.0f, effectiveArmor));
        return (std::max)(0.0f, incomingDamage * (1.0f - protection / 25.0f));
    }

    // RL-car impacts damage Minecraft living entities in proportion to the car's speed.
    // Speed is expressed in Rocket League units/s; 120 units/s equals one MC block/s.
    inline float LivingEntityImpactDamage(float speedRLUnitsPerSecond,
                                          float damagePerSpeed = 0.01f,
                                          float maximumDamage = 20.0f)
    {
        if (!std::isfinite(speedRLUnitsPerSecond) || speedRLUnitsPerSecond <= 0.0f ||
            !std::isfinite(damagePerSpeed) || damagePerSpeed <= 0.0f ||
            !std::isfinite(maximumDamage) || maximumDamage <= 0.0f) return 0.0f;
        return std::clamp(speedRLUnitsPerSecond * damagePerSpeed, 0.0f, maximumDamage);
    }

    // TNT/creeper blast scaling follows Minecraft's distance formula. A solid block intersecting
    // the center-to-car ray reduces exposure to 20% (a single ray is an intentionally cheap,
    // deterministic approximation of Minecraft's many-ray exposure sampling).
    inline float ExplosionDamage(float distanceRL, float radiusBlocks, bool blocked)
    {
        if (!std::isfinite(distanceRL) || !std::isfinite(radiusBlocks) ||
            distanceRL < 0.0f || radiusBlocks <= 0.0f) return 0.0f;
        const float radiusRL = radiusBlocks * 120.0f;
        if (distanceRL >= radiusRL) return 0.0f;
        const float visibility = blocked ? 0.20f : 1.0f;
        const float impact = (std::max)(0.0f, 1.0f - distanceRL / radiusRL) * visibility;
        if (impact <= 0.0f) return 0.0f;
        const float raw = ((impact * impact + impact) * 0.5f) * 7.0f * (radiusBlocks * 2.0f) + 1.0f;
        return std::floor((std::max)(0.0f, raw));
    }

    // Java Edition 1.21.11 kinetic weapon damage: item/Sharpness damage is added after
    // floor(relativeSpeed * damageMultiplier). Speeds are projected along the attack ray in blocks/s.
    inline float KineticSpearDamage(float baseDamage, float attackerForwardSpeedBlocksPerSecond,
                                    float targetForwardSpeedBlocksPerSecond, float damageMultiplier)
    {
        if (!std::isfinite(baseDamage) || !std::isfinite(attackerForwardSpeedBlocksPerSecond) ||
            !std::isfinite(targetForwardSpeedBlocksPerSecond) || !std::isfinite(damageMultiplier))
            return 0.1f;
        const float relativeSpeed = (std::max)(0.0f,
            attackerForwardSpeedBlocksPerSecond - targetForwardSpeedBlocksPerSecond);
        const float multiplier = std::clamp(damageMultiplier, 0.0f, 16.0f);
        const float kineticDamage = std::floor(relativeSpeed * multiplier);
        return std::clamp((std::max)(0.1f, baseDamage) + kineticDamage, 0.1f, 100.0f);
    }

    inline float BallKnockbackDeltaSpeed(float attackDamage, int knockbackLevel,
                                         float baseDelta = 750.0f, float perDamage = 360.0f,
                                         float perLevel = 1250.0f, float maximumDelta = 5000.0f)
    {
        const float damage = std::isfinite(attackDamage) ? (std::max)(0.0f, attackDamage) : 0.0f;
        const int level = (std::max)(0, (std::min)(knockbackLevel, 10));
        if (!std::isfinite(baseDelta) || !std::isfinite(perDamage) || !std::isfinite(perLevel) ||
            !std::isfinite(maximumDelta) || maximumDelta <= 0.0f) return 0.0f;
        return std::clamp(baseDelta + damage * perDamage + static_cast<float>(level) * perLevel, 0.0f, maximumDelta);
    }

    inline float ArrowBallKnockbackDeltaSpeed(float arrowDamage, float baseDelta = 1200.0f,
                                               float perDamage = 350.0f, float maximumDelta = 3500.0f)
    {
        const float damage = std::isfinite(arrowDamage) ? std::clamp(arrowDamage, 0.1f, 100.0f) : 2.0f;
        if (!std::isfinite(baseDelta) || !std::isfinite(perDamage) || !std::isfinite(maximumDelta) || maximumDelta <= 0.0f)
            return 0.0f;
        return std::clamp(baseDelta + damage * perDamage, 0.0f, maximumDelta);
    }

    inline float ArrowCarKnockbackDeltaSpeed(float arrowDamage, float baseDelta = 350.0f,
                                              float perDamage = 30.0f, float maximumDelta = 2000.0f)
    {
        const float damage = std::isfinite(arrowDamage) ? std::clamp(arrowDamage, 0.1f, 100.0f) : 2.0f;
        if (!std::isfinite(baseDelta) || !std::isfinite(perDamage) || !std::isfinite(maximumDelta) || maximumDelta <= 0.0f)
            return 0.0f;
        return std::clamp(baseDelta + damage * perDamage, 0.0f, maximumDelta);
    }

    inline float ArrowBallCarImpactDamage(float ballSpeed)
    {
        if (!std::isfinite(ballSpeed) || ballSpeed < 500.0f) return 0.0f;
        return std::clamp((ballSpeed - 200.0f) / 800.0f, 0.5f, 4.0f);
    }

    inline float CarKnockbackDeltaSpeed(int knockbackLevel, float baseDelta = 450.0f,
                                        float perLevel = 650.0f, float maximumDelta = 3500.0f)
    {
        const int level = (std::max)(0, (std::min)(knockbackLevel, 10));
        // Values are configurable in rlmc-balance.ini; weapon damage remains independent.
        if (!std::isfinite(baseDelta) || !std::isfinite(perLevel) ||
            !std::isfinite(maximumDelta) || maximumDelta <= 0.0f) return 0.0f;
        return std::clamp(baseDelta + static_cast<float>(level) * perLevel, 0.0f, maximumDelta);
    }

    // A kinetic spear is active while the use button is held, so its transport carries samples,
    // not discrete swing events. Accept one hit when contact begins, suppress repeats while the
    // ray remains on the same RL target, and allow re-hits only after contact has been lost for
    // the vanilla spear's 10-tick (500 ms) cooldown. A missing sample longer than 250 ms is
    // treated as a possible use-release/disconnect; it does not bypass the lost-contact cooldown.
    struct KineticSpearContactState
    {
        std::uintptr_t targetToken = 0;
        bool targetIsBall = false;
        bool touching = false;
        bool hitThisContact = false;
        std::chrono::steady_clock::time_point lastSample{};
        std::chrono::steady_clock::time_point contactLostAt{};
    };

    inline bool AcceptKineticSpearHit(KineticSpearContactState& state, std::uintptr_t targetToken,
                                      bool targetIsBall, std::chrono::steady_clock::time_point now)
    {
        using namespace std::chrono;
        if (state.touching && state.lastSample != steady_clock::time_point{} &&
            now - state.lastSample > milliseconds(250))
        {
            state.touching = false;
            state.hitThisContact = false;
            state.contactLostAt = state.lastSample;
        }

        if (targetToken == 0)
        {
            if (state.touching)
            {
                state.touching = false;
                state.hitThisContact = false;
                state.contactLostAt = now;
            }
            state.lastSample = now;
            return false;
        }

        const bool sameTarget = state.targetToken == targetToken && state.targetIsBall == targetIsBall;
        if (!sameTarget)
        {
            state.targetToken = targetToken;
            state.targetIsBall = targetIsBall;
            state.touching = true;
            state.hitThisContact = true;
            state.lastSample = now;
            state.contactLostAt = steady_clock::time_point{};
            return true;
        }

        if (state.touching)
        {
            state.lastSample = now;
            if (!state.hitThisContact &&
                (state.contactLostAt == steady_clock::time_point{} ||
                 now - state.contactLostAt >= milliseconds(500)))
            {
                state.hitThisContact = true;
                state.contactLostAt = steady_clock::time_point{};
                return true;
            }
            return false;
        }

        state.touching = true;
        state.lastSample = now;
        if (state.contactLostAt == steady_clock::time_point{} ||
            now - state.contactLostAt >= milliseconds(500))
        {
            state.hitThisContact = true;
            state.contactLostAt = steady_clock::time_point{};
            return true;
        }

        state.hitThisContact = false;
        return false;
    }
}
