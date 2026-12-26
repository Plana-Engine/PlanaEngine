#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::water {

// On a river or still water: what appears where a body drops into it.
struct WaterSplashComponent {
    core::PrefabPath Prefab;
    f32 MinDropSpeedMps = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// On a river or a sea: what flies up where its water breaks, such as rapids and the waves on a beach.
struct WaterSprayComponent {
    core::ParticleEffectPath Effect;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WaterWriteKey;

// A dynamic body or a character that reaches through the surface, taken as an ellipsoid.
struct WaterContact {
    core::WorldPosition64 Center{};
    core::Vec3 MovedM{0.0f, 0.0f, 0.0f};  // through the water, since the tick before
    core::Vec3 WaterVelocityMps{0.0f, 0.0f, 0.0f};
    f64 SurfaceY = 0.0;
    f32 HalfWidthM = 0.0f;
    f32 HalfHeightM = 0.0f;
};

struct WaterStep {
    u64 Tick = 0;
    f32 DeltaSec = 0.0f;
    std::vector<WaterContact> Contacts;
};

// What touched water in the last ticks, for the waves the renderer draws.
struct WaterContacts {
    static constexpr std::string_view ResourceName = "WaterContacts";
    using WriteKey = WaterWriteKey;

    static constexpr usize MaxSteps = 8;

    std::vector<WaterStep> RecentSteps;  // one per tick, oldest first
};

// A place where water breaks and throws up spray for a moment. Its effect lets go of it when the moment is over.
struct WaterSpraySource {
    core::ParticleEffectPath Effect;
    core::WorldPosition64 Position{};
    core::Vec3 Direction = core::Axis::Up;
    f32 LeftSec = 0.0f;
};

struct WaterSpray {
    static constexpr std::string_view ResourceName = "WaterSpray";
    using WriteKey = WaterWriteKey;

    static constexpr usize MaxSources = 24;

    std::array<WaterSpraySource, MaxSources> Sources;
};

}  // namespace plana::water
