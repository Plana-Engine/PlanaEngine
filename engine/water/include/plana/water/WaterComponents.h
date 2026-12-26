#pragma once

#include <memory>

#include "plana/asset/SeaShoreMap.h"
#include "plana/asset/WaterFlowMap.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/water/SeaWaves.h"
#include "plana/water/ShoreWaves.h"
#include "plana/world/EntityRef.h"

namespace plana::water {

struct WaterWriteKey;

// Running water baked by the cooker over a terrain model; the entity stands where that terrain stands.
struct RiverComponent {
    core::WaterFlowPath Flow;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RiverRuntimeComponent {
    using WriteKey = WaterWriteKey;
    using RuntimeOf = RiverComponent;

    // Null when the flow could not be read.
    std::shared_ptr<const asset::WaterFlowMap> Flow;
    std::shared_ptr<const asset::RiverBanks> Banks;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A beach the waves of the sea run up, baked by the cooker over a terrain model; the entity stands where that terrain
// stands. The sea has one beach: the first of the scene.
struct SeaShoreComponent {
    core::SeaShorePath Shore;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SeaShoreRuntimeComponent {
    using WriteKey = WaterWriteKey;
    using RuntimeOf = SeaShoreComponent;

    std::shared_ptr<const asset::SeaShoreMap> Map;  // null when the shore could not be read

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Water that does not run. Its surface is a rectangle around the entity's origin.
struct StillWaterComponent {
    core::Vec2 HalfExtentsXzM{5.0f, 5.0f};
    f32 DepthM = 2.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Open water whose waves follow the wind, which blows along the entity's -Z. The still water is level with the entity:
// move the entity up and down for the tide.
struct SeaComponent {
    core::Vec2 HalfExtentsXzM{2000.0f, 2000.0f};
    f32 DepthM = 20.0f;
    f32 WindSpeedMps = 8.5f;
    f32 FetchM = 45000.0f;
    core::MaterialPath Material;  // unset: the sea moves things but is not seen

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] bool operator==(const SeaComponent&) const = default;
};

struct SeaRuntimeComponent {
    using WriteKey = WaterWriteKey;
    using RuntimeOf = SeaComponent;

    SeaComponent MadeFor;
    std::shared_ptr<const SeaWaves> Waves;
    ShoreWaveTrain ShoreWaves;
    std::shared_ptr<const SeaSurface> Surface;  // null until the sea has moved once
    std::shared_ptr<const SeaSurface> TickBefore;  // null when time jumped
    world::EntityRef Beach{};  // the first of the scene

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::water
