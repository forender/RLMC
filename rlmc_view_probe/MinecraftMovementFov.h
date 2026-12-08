#pragma once

#include <algorithm>
#include <cmath>

namespace rlmc::minecraft_movement
{
    inline constexpr float kSprintFovBoostDegrees = 7.0f;

    inline float EffectiveCameraFov(float baseFov, bool sprinting) noexcept
    {
        if (!std::isfinite(baseFov)) return 90.0f;
        const float offset = sprinting ? kSprintFovBoostDegrees : 0.0f;
        return std::clamp(baseFov + offset, 30.0f, 150.0f);
    }
}
