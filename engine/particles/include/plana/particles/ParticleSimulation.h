#pragma once

#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/particles/ParticleComponents.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::particles {

// Every particle effect (particles are not entities): effects on entities with a ParticleEffectComponent and effects
// game code plays at a place. The particles themselves are simulated, sorted and drawn on the GPU in game time; this
// class keeps the loaded effect files and decides when and where particles start, in the ParticleInstances resource
// (ParticleComponents.h).
//
// Two steps: Step, in the "particles.step" fixed-tick system, takes the World's ParticlePlayRequest and
// ParticleBurstRequest requests and follows the entities (it only reads their components). AdvanceFrame, once per
// rendered frame with that frame's game time (0 while paused), ages the instances, counts the particles each emitter
// starts this frame and drops finished instances. Particles are visual only: nothing in gameplay, physics or the
// network reads them, and nothing here writes a component, so the instances are visual state outside the simulation
// that may change per rendered frame (AGENTS.md rules `ecs-state-placement`, `multiplayer-ready`). Live counts the
// renderer read back are telemetry for Inspect only. Not deterministic across machines (the GPU and the frame rate
// decide the particles).
// What ParticleSimulation::Step reads, writes and takes: the effects on entities (read only), the instances and this
// tick's play and burst requests.
using ParticleStepWorld = world::SystemWorld<
    world::Reads<world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<ParticleInstances>,
    world::Sends<>,
    world::Takes<ParticlePlayRequest, ParticleBurstRequest>>;

class ParticleSimulation {
public:
    // An engine service (plana/world/EngineService.h): the particles.step system declares it to call Step.
    static constexpr std::string_view ServiceName = "ParticleSimulation";

    // ParticleEffectComponent and the play and burst requests, for scenes and game code (Runtime registers them).
    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    // Starts the requested played effects, follows every entity with a ParticleEffect, hands the requested bursts to
    // their instances, picks up reloaded effect files and detaches instances whose entity is gone.
    void Step(ParticleStepWorld TargetWorld);

    // One rendered frame of FrameDeltaSec game time: counts the particles every emitter starts (continuous emission
    // and pending bursts) and removes instances whose particles have all ended. FrameDeltaSec <= 0 (paused) starts
    // nothing and keeps the bursts. Bumps ParticleInstances::FrameSerial.
    static void AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec);

    // Counts the renderer read back (keys it does not list count 0).
    static void SetLiveParticleCounts(ParticleInstances& Instances, std::span<const ParticleLiveCount> Counts);

    // Drops every instance (scene load; World::Clear drops the requests). Loaded effect files stay.
    static void Clear(ParticleInstances& Instances);

    [[nodiscard]] core::Json Inspect(const ParticleInstances& Instances) const;

private:
    void ResolveInstance(ParticleEffectInstance& Instance, std::shared_ptr<const ParticleEffectDescription> Source);
    void RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    // Counters naming new played instances and emitter keys (never reused, also across scene loads).
    u64 PlayedTotal = 0;
    u64 RenderKeyTotal = 0;
};

// The particle systems and service (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   particles.step (Animation): ParticleSimulation::Step, after game systems sent this tick's requests.
//   particles.frame (FrameUpdate): ParticleSimulation::AdvanceFrame with the rendered frame's game time.
// Puts Particles in TargetWorld as an engine service, and an empty ParticleInstances resource; Particles must outlive
// TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    ParticleSimulation& Particles
);

}  // namespace plana::particles
