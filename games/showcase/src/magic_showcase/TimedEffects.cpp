#include "plana/games/showcase/magic_showcase/TimedEffects.h"

#include <algorithm>

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/magic_showcase/SmoothRamp.h"
#include "plana/games/showcase/magic_showcase/Wobble.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::games::showcase {

namespace {

constexpr f32 ShortestSec = 1e-3f;
constexpr f32 SmallestScale = 1e-3f;

using PulseWorld =
    gameplay::GameWorld<world::Reads<world::FixedTime>, world::Writes<LightPulseComponent, world::PointLightComponent>>;
using MotionWorld = gameplay::
    GameWorld<world::Reads<world::FixedTime>, world::Writes<GrowComponent, SwayComponent, world::TransformComponent>>;
using LifetimeWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, world::GlobalTransformComponent>,
    world::Writes<ExpireComponent, SpawnAfterComponent>>;
using BreakWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, physics::RigidBodyRuntimeComponent, world::GlobalTransformComponent>,
    world::Writes<
        BreakAwayComponent,
        physics::RigidBodyComponent,
        physics::ColliderComponent,
        world::ParticleEffectComponent>>;

void PulseLights(PulseWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<LightPulseComponent, world::PointLightComponent>(
        [&](world::EntityId /*Entity*/, LightPulseComponent& Pulse, world::PointLightComponent& Light) {
            Pulse.AgeSec += DeltaSec;
            const f32 LitSec = Pulse.AgeSec - Pulse.DelaySec;
            const f32 Rise = SmoothRamp(LitSec / std::max(Pulse.RiseSec, ShortestSec));
            const f32 FallingSec = LitSec - Pulse.RiseSec - Pulse.HoldSec;
            const f32 Left = 1.0f - std::clamp(FallingSec / std::max(Pulse.FallSec, ShortestSec), 0.0f, 1.0f);
            Light.IntensityLm = Pulse.PeakLm * Rise * Left * Left * Left;
        }
    );
}

void MoveParts(MotionWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<GrowComponent>([&](world::EntityId Entity, GrowComponent& Grow) {
        Grow.AgeSec += DeltaSec;
        const f32 GrownSec = Grow.AgeSec - Grow.DelaySec;
        const f32 Missing = 1.0f - std::clamp(GrownSec / std::max(Grow.GrowSec, ShortestSec), 0.0f, 1.0f);
        const f32 Shrunk = SmoothRamp((GrownSec - Grow.GrowSec - Grow.HoldSec) / std::max(Grow.ShrinkSec, ShortestSec));
        const f32 Size = (1.0f - (Missing * Missing * Missing)) * (1.0f - Shrunk);
        world::TransformComponent Transform = World.Get<world::TransformComponent>(Entity);
        Transform.Scale = Grow.Scale * std::max(Size, SmallestScale);
        World.Set(Entity, Transform);
    });
    World.Each<SwayComponent>([&](world::EntityId Entity, SwayComponent& Sway) {
        Sway.AgeSec += DeltaSec;
        const core::Vec3 Wind = Wobble(Sway.AgeSec, Sway.SpeedHz);
        const f32 PitchRadians = core::ToRadians(Sway.PitchDeg).Value;
        world::TransformComponent Transform = World.Get<world::TransformComponent>(Entity);
        Transform.Rotation = glm::angleAxis(Wind.x * PitchRadians, core::Axis::Right) *
            glm::angleAxis(Wind.y * PitchRadians * 0.5f, core::Axis::Forward);
        Transform.Scale = {1.0f + (Wind.z * Sway.StretchRatio * 0.5f), 1.0f, 1.0f + (Wind.x * Sway.StretchRatio)};
        World.Set(Entity, Transform);
    });
}

void EndAndStart(LifetimeWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<ExpireComponent>([&](world::EntityId Entity, ExpireComponent& Expire) {
        if (Expire.RemainingSec <= 0.0f) {
            return;
        }
        Expire.RemainingSec -= DeltaSec;
        if (Expire.RemainingSec <= 0.0f) {
            World.GetCommands().Despawn(Entity);
        }
    });
    World.Each<SpawnAfterComponent, world::GlobalTransformComponent>(
        [&](world::EntityId /*Entity*/, SpawnAfterComponent& Later, const world::GlobalTransformComponent& Place) {
            Later.AgeSec += DeltaSec;
            if (!Later.Spawned && Later.AgeSec >= Later.DelaySec) {
                Later.Spawned = true;
                World.GetCommands().SpawnPrefab(Later.Prefab, {.Position = Place.Position, .Rotation = Place.Rotation});
            }
        }
    );
}

// A loose piece that suddenly slows down has hit something and throws up dust.
void PuffDust(BreakWorld& World, world::EntityId Entity, BreakAwayComponent& Piece) {
    const auto* const Moving = World.TryGet<physics::RigidBodyRuntimeComponent>(Entity);
    if (Moving == nullptr || Piece.DustPuffs == 0u) {
        return;
    }
    const f32 SpeedMps = glm::length(Moving->LinearVelocityMps);
    const bool StillFalling = Moving->LinearVelocityMps.y < -2.0f;
    if (Piece.SpeedMps - SpeedMps > Piece.DustSlowdownMps && !StillFalling) {
        --Piece.DustPuffs;
        World.GetCommands().SpawnPrefab(
            Piece.Dust,
            {.Position = World.Get<world::GlobalTransformComponent>(Entity).Position}
        );
    }
    Piece.SpeedMps = SpeedMps;
}

void BreakPieces(BreakWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<BreakAwayComponent>([&](world::EntityId Entity, BreakAwayComponent& Piece) {
        Piece.AgeSec += DeltaSec;
        if (Piece.Loose) {
            PuffDust(World, Entity, Piece);
            return;
        }
        if (Piece.AgeSec < Piece.DelaySec) {
            return;
        }
        Piece.Loose = true;
        if (auto* const Body = World.TryGet<physics::RigidBodyComponent>(Entity)) {
            Body->Enabled = true;
        }
        if (auto* const Shape = World.TryGet<physics::ColliderComponent>(Entity)) {
            Shape->Enabled = true;
        }
        if (auto* const Effect = World.TryGet<world::ParticleEffectComponent>(Entity)) {
            Effect->EffectPath = Piece.Trail;
            Effect->Playback = core::ParticlePlayback::Once;
        }
    });
}

}  // namespace

const core::TypeDescriptor& LightPulseComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LightPulseComponent>("Showcase: brings its point light up and down once")
            .Field("PeakLm", &LightPulseComponent::PeakLm)
            .Field("DelaySec", &LightPulseComponent::DelaySec)
            .Field("RiseSec", &LightPulseComponent::RiseSec)
            .Field("HoldSec", &LightPulseComponent::HoldSec)
            .Field("FallSec", &LightPulseComponent::FallSec)
            .Field("AgeSec", &LightPulseComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GrowComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GrowComponent>("Showcase: grows its entity from nothing, holds it and shrinks it away")
            .Field("DelaySec", &GrowComponent::DelaySec)
            .Field("GrowSec", &GrowComponent::GrowSec)
            .Field("HoldSec", &GrowComponent::HoldSec)
            .Field("ShrinkSec", &GrowComponent::ShrinkSec)
            .Field("Scale", &GrowComponent::Scale)
            .Field("AgeSec", &GrowComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SwayComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SwayComponent>("Showcase: swings its entity a little, like cloth in the wind")
            .Field("PitchDeg", &SwayComponent::PitchDeg)
            .Field("SpeedHz", &SwayComponent::SpeedHz)
            .Field("StretchRatio", &SwayComponent::StretchRatio)
            .Field("AgeSec", &SwayComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ExpireComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ExpireComponent>("Showcase: removes its entity after a time")
            .Field("RemainingSec", &ExpireComponent::RemainingSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SpawnAfterComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SpawnAfterComponent>("Showcase: spawns a prefab at its place once, after a delay")
            .Field("Prefab", &SpawnAfterComponent::Prefab)
            .Field("DelaySec", &SpawnAfterComponent::DelaySec)
            .Field("AgeSec", &SpawnAfterComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Field("Spawned", &SpawnAfterComponent::Spawned)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BreakAwayComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BreakAwayComponent>("Showcase: hands its entity to physics after a time")
            .Field("DelaySec", &BreakAwayComponent::DelaySec)
            .Field("Dust", &BreakAwayComponent::Dust)
            .Describe("Spawned where the loose piece hits something")
            .Field("Trail", &BreakAwayComponent::Trail)
            .Describe("Effect the entity's ParticleEffect plays once it is loose")
            .Field("DustSlowdownMps", &BreakAwayComponent::DustSlowdownMps)
            .Describe("Losing this much speed in one tick counts as a hit")
            .Field("DustPuffs", &BreakAwayComponent::DustPuffs)
            .Describe("Most hits that throw up dust")
            .Field("AgeSec", &BreakAwayComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Field("SpeedMps", &BreakAwayComponent::SpeedMps)
            .ReadOnlyNotSaved()
            .Field("Loose", &BreakAwayComponent::Loose)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterTimedEffectsComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<LightPulseComponent>();
    Components.RegisterComponent<GrowComponent>();
    Components.RegisterComponent<SwayComponent>();
    Components.RegisterComponent<ExpireComponent>();
    Components.RegisterComponent<SpawnAfterComponent>();
    Components.RegisterComponent<BreakAwayComponent>();
}

void RegisterTimedEffectsSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.pulse_lights", .Stage = world::SystemStage::PrePhysics}, PulseLights);
    Systems.Add(
        {.Name = "showcase.move_parts", .Stage = world::SystemStage::PrePhysics, .After = {"showcase.fly_bolts"}},
        MoveParts
    );
    Systems.Add(
        {.Name = "showcase.end_and_start", .Stage = world::SystemStage::PrePhysics, .After = {"showcase.move_parts"}},
        EndAndStart
    );
    Systems.Add(
        {.Name = "showcase.break_pieces", .Stage = world::SystemStage::PrePhysics, .After = {"showcase.end_and_start"}},
        BreakPieces
    );
}

}  // namespace plana::games::showcase
