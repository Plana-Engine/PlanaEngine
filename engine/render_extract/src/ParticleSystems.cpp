#include "plana/render_extract/ParticleSystems.h"

#include <algorithm>
#include <vector>

#include "RenderExtractWriteKey.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::render_extract {

namespace {

using ParticlesStepView = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::ParticleEffectComponent,
        water::WaterSpray>,
    world::Writes<particles::ParticleInstances, world::ParticleEffectRuntimeComponent>,
    world::Sends<>,
    world::Takes<world::ParticleBurstRequest>>;

void AppendSpray(const water::WaterSpray& Spray, std::vector<particles::ParticleSourceState>& Sources) {
    constexpr u64 SprayIdSeed = 0x5072'6179;
    for (usize Index = 0; Index < Spray.Sources.size(); ++Index) {
        const water::WaterSpraySource& Source = Spray.Sources[Index];
        if (Source.Effect.IsSet()) {
            Sources.push_back({
                .Id = core::Uuid::FromSeed(SprayIdSeed, Index),
                .EffectPath = Source.Effect,
                .Origin = Source.Position,
                .Axis = Source.Direction,
                .Emitting = Source.LeftSec > 0.0f,
            });
        }
    }
}

template <typename ViewType>
void StepParticlesWithSimulation(ViewType& TargetWorld, particles::ParticleSimulation& Particles) {
    particles::ParticleInstances& Instances = TargetWorld.template GetResource<particles::ParticleInstances>();
    const world::FixedTime& Time = TargetWorld.template GetResource<world::FixedTime>();
    const std::vector<world::ParticleBurstRequest> Bursts =
        TargetWorld.template TakeRequests<world::ParticleBurstRequest>();
    std::vector<world::EntityId> Entities;
    std::vector<particles::ParticleSourceState> Sources;
    TargetWorld.template Each<
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::ParticleEffectComponent,
        world::ParticleEffectRuntimeComponent>([&](world::EntityId Entity,
                                                   const world::GlobalTransformComponent& Transform,
                                                   const world::GlobalVisibilityComponent& Visibility,
                                                   const world::ParticleEffectComponent& Component,
                                                   const world::ParticleEffectRuntimeComponent& Runtime) {
        const core::Uuid Id = TargetWorld.GetUuid(Entity);
        const auto RequestedBursts =
            static_cast<u32>(std::ranges::count_if(Bursts, [&Id](const world::ParticleBurstRequest& Burst) {
                return Burst.Effect.Id == Id;
            }));
        Entities.push_back(Entity);
        Sources.push_back(
            particles::ParticleSourceState{
                .Id = Id,
                .EffectPath = Component.EffectPath,
                .Origin = Transform.Position,
                .Axis = Transform.GetForward(),
                .Emitting = Visibility.Visible,
                .Playback = Component.Playback,
                .RequestedBursts = RequestedBursts,
                .PlayedSec = Runtime.PlayedSec,
            }
        );
    });
    if (const auto* const Spray = TargetWorld.template TryGetResource<water::WaterSpray>()) {
        AppendSpray(*Spray, Sources);
    }
    Particles.Step(Instances, Sources, Time.DeltaSec, Time.IsPaused());
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        const world::EntityId Entity = Entities[Index];
        const particles::ParticleSourceState& Source = Sources[Index];
        if (auto* const Runtime = TargetWorld.template TryGet<world::ParticleEffectRuntimeComponent>(Entity)) {
            Runtime->PlayedSec = Source.PlayedSec;
        }
        if (Source.Despawn) {
            TargetWorld.GetCommands().Despawn(Entity);
        }
    }
}

using ParticlesSystemWorld = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::ParticleEffectComponent,
        water::WaterSpray>,
    world::Writes<particles::ParticleSimulation, particles::ParticleInstances, world::ParticleEffectRuntimeComponent>,
    world::Sends<>,
    world::Takes<world::ParticleBurstRequest>>;

void StepParticles(ParticlesSystemWorld& World) {
    StepParticlesWithSimulation(World, World.GetResource<particles::ParticleSimulation>());
}

using ParticleFrameSystemWorld =
    world::SystemWorld<world::Reads<world::FrameTime>, world::Writes<particles::ParticleInstances>>;

void AdvanceParticleFrame(ParticleFrameSystemWorld& World) {
    const world::FrameTime& Time = World.GetResource<world::FrameTime>();
    particles::ParticleSimulation::AdvanceFrame(
        World.GetResource<particles::ParticleInstances>(),
        static_cast<f32>(Time.GameDeltaSec),
        Time.Frame
    );
}

}  // namespace

void StepWorldParticles(world::World& TargetWorld, particles::ParticleSimulation& Particles) {
    ParticlesStepView View(TargetWorld, RenderExtractWrite);
    StepParticlesWithSimulation(View, Particles);
}

core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    particles::ParticleSimulation& Particles
) {
    TargetWorld.SetService(Particles);
    TargetWorld.SetResource(particles::ParticleInstances{});
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "render_extract.particles_step",
             .Stage = world::SystemStage::Animation,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &StepParticles,
            RenderExtractWrite
        ),
        world::MakeSystem(
            {.Name = "render_extract.particles_frame", .Stage = world::SystemStage::FrameUpdate},
            &AdvanceParticleFrame,
            RenderExtractWrite
        ),
    });
}

}  // namespace plana::render_extract
