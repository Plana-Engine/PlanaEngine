#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

#include "WaterWriteKey.h"
#include "plana/core/Random.h"
#include "plana/water/Water.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::water {

const core::TypeDescriptor& WaterSprayComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WaterSprayComponent>("What flies up where this water breaks: rapids, waves on a beach")
            .Field("Effect", &WaterSprayComponent::Effect)
            .Describe("Particle effect that plays near the camera while water breaks; its forward is up and downstream")
            .Build();
    return Descriptor;
}

namespace {

using SprayWorld = world::SystemWorld<
    world::Reads<
        RiverRuntimeComponent,
        StillWaterComponent,
        SeaComponent,
        SeaRuntimeComponent,
        SeaShoreRuntimeComponent,
        WaterSprayComponent,
        world::GlobalTransformComponent,
        world::ActiveCamera,
        world::FixedTime>,
    world::Writes<WaterSpray>,
    world::Sends<>,
    world::Takes<>>;

// Looks at one place near the camera, chosen by chance.
[[nodiscard]] std::optional<WaterSpraySource> FindSpray(
    const SprayWorld& World,
    const core::WorldPosition64& Viewer,
    core::RandomStream& Random
) {
    constexpr f32 NearM = 2.0f;
    constexpr f32 ReachM = 45.0f;
    const f32 AwayM = Random.NextFloatInRange(NearM, ReachM);
    const f32 AngleRad = Random.NextFloatInRange(0.0f, 2.0f * std::numbers::pi_v<f32>);
    const core::Vec3 Aside{AwayM * std::cos(AngleRad), 0.0f, AwayM * std::sin(AngleRad)};
    const std::optional<WaterInfo> Water = FindWater(World, Viewer.Translated(Aside));
    if (!Water || Water->Breaking <= Random.NextFloat01()) {
        return std::nullopt;
    }
    const auto* const Spray = World.TryGet<WaterSprayComponent>(Water->Water);
    if (Spray == nullptr || !Spray->Effect.IsSet()) {
        return std::nullopt;
    }
    constexpr f32 UpMps = 1.8f;
    return WaterSpraySource{
        .Effect = Spray->Effect,
        .Position = Water->Surface,
        .Direction = glm::normalize(Water->VelocityMps + UpMps * core::Axis::Up),
        .LeftSec = Random.NextFloatInRange(0.12f, 0.3f),
    };
}

void RaiseSpray(SprayWorld& World) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const auto* const Viewer = World.TryGet<world::GlobalTransformComponent>(world::ActiveCameraOf(World));
    const bool HasSpray = World.Find<WaterSprayComponent>().IsValid();
    WaterSpray& Spray = World.GetResource<WaterSpray>();
    for (usize Index = 0; Index < WaterSpray::MaxSources; ++Index) {
        WaterSpraySource& Source = Spray.Sources[Index];
        Source.LeftSec = std::max(Source.LeftSec - Time.DeltaSec, 0.0f);
        if (Source.LeftSec > 0.0f || Viewer == nullptr || !HasSpray) {
            continue;
        }
        core::RandomStream Random = core::RandomStream::FromKeys({Time.Tick, Index});
        constexpr u32 Looks = 6;
        for (u32 Look = 0; Look < Looks; ++Look) {
            if (const std::optional<WaterSpraySource> Found = FindSpray(World, Viewer->Position, Random)) {
                Source = *Found;
                break;
            }
        }
    }
}

}  // namespace

core::Result<void> AddWaterSpraySystems(world::SystemScheduler& Systems, world::World& TargetWorld) {
    TargetWorld.SetResource(WaterSpray{});
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "water.raise_spray", .Stage = world::SystemStage::Animation},
            &RaiseSpray,
            WaterWrite
        )
    );
}

}  // namespace plana::water
