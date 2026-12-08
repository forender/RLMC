#pragma once

#include "TriangleMeshCollision.h"

#include <algorithm>
#include <cmath>

namespace rlmc::explosion_physics
{
    using rlmc::triangle_mesh_collision::Point3;

    struct Result
    {
        bool affected = false;
        Point3 velocity{};
        float distance = 0.0f;
        float deltaSpeed = 0.0f;
    };

    // A bounded radial impulse in RL world units. The upward bias makes ground-level TNT
    // visibly launch cars/balls instead of only pushing them sideways. This helper is pure so
    // it can be tested independently from the BakkesMod wrappers.
    inline Result ApplyRadialImpulse(Point3 position, Point3 velocity, Point3 center,
                                    float radius, float strength = 1.0f)
    {
        Result result{};
        result.velocity = velocity;
        if (!rlmc::triangle_mesh_collision::IsFinite(position) ||
            !rlmc::triangle_mesh_collision::IsFinite(velocity) ||
            !rlmc::triangle_mesh_collision::IsFinite(center) ||
            !std::isfinite(radius) || radius <= 0.0f ||
            !std::isfinite(strength) || strength <= 0.0f)
            return result;

        Point3 direction{
            position.x - center.x,
            position.y - center.y,
            position.z - center.z
        };
        const float distanceSquared = rlmc::triangle_mesh_collision::LengthSquared(direction);
        if (!std::isfinite(distanceSquared) || distanceSquared >= radius * radius)
            return result;
        const float distance = std::sqrt((std::max)(0.0f, distanceSquared));
        if (distance > 1.0e-3f)
        {
            direction.x /= distance;
            direction.y /= distance;
            direction.z /= distance;
        }
        else
        {
            direction = {0.0f, 0.0f, 1.0f};
        }

        // Bias toward world-up (RL +Z), then normalize so the impulse cap remains consistent.
        direction.z += 0.42f;
        const float directionLength = std::sqrt(rlmc::triangle_mesh_collision::LengthSquared(direction));
        if (!std::isfinite(directionLength) || directionLength <= 1.0e-6f) return result;
        direction.x /= directionLength;
        direction.y /= directionLength;
        direction.z /= directionLength;

        const float falloff = std::clamp(1.0f - distance / radius, 0.0f, 1.0f);
        const float maxImpulse = std::clamp(radius * 1.55f, 450.0f, 1600.0f) * strength;
        const float deltaSpeed = maxImpulse * falloff;
        if (!std::isfinite(deltaSpeed) || deltaSpeed <= 0.0f) return result;

        result.affected = true;
        result.distance = distance;
        result.deltaSpeed = deltaSpeed;
        result.velocity = {
            velocity.x + direction.x * deltaSpeed,
            velocity.y + direction.y * deltaSpeed,
            velocity.z + direction.z * deltaSpeed
        };
        if (!rlmc::triangle_mesh_collision::IsFinite(result.velocity))
        {
            result.affected = false;
            result.velocity = velocity;
            result.deltaSpeed = 0.0f;
        }
        return result;
    }
}
