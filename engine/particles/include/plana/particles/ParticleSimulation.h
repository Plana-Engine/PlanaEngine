#pragma once

#include <map>
#include <memory>
#include <set>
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
#include "plana/world/Time.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::particles {

// Every particle effect (particles are not entities): the effects of entities with a ParticleEffectComponent. The
// particles themselves are simulated, sorted and drawn on the GPU in game time; this
// class keeps the loaded effect files and decides when and where particles start, in the ParticleInstances resource
// (ParticleComponents.h).
//
// Two steps: Step, in the "particles.step" fixed-tick system, follows the entities, takes the World's
// ParticleBurstRequest requests and despawns Once effects whose emission has ended (counting their fixed-tick time in
// ParticleEffectRuntimeComponent). AdvanceFrame, once per
// rendered frame with that frame's game time (0 while paused), ages the instances, counts the particles each emitter
// starts this frame and drops finished instances. Particles are visual only: nothing in gameplay, physics or the
// network reads them, and only a Once effect's tick time and despawn touch the World, so the instances are visual state
// outside the simulation that may change per rendered frame (AGENTS.md rules `ecs-state-placement`,
// `multiplayer-ready`). Live counts the renderer read back are telemetry for Inspect only. Not deterministic across
// machines (the GPU and the frame rate decide the particles). What ParticleSimulation::Step reads, writes and takes:
// the effects on entities, the instances, the time Once effects have played and this tick's burst requests.
using ParticleStepWorld = world::SystemWorld<
    world::Reads<world::FixedTime, world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<ParticleInstances, ParticleEffectRuntimeComponent>,
    world::Sends<>,
    world::Takes<ParticleBurstRequest>>;

class ParticleSimulation {
public:
    // An engine service (plana/world/EngineService.h): the particles.step system declares it to call Step.
    static constexpr std::string_view ServiceName = "ParticleSimulation";

    // ParticleEffectComponent, its runtime component and the burst request, for scenes and game code (Runtime registers
    // them).
    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    // Follows every entity with a ParticleEffect, hands the requested bursts to their instances, picks up reloaded
    // effect files, detaches instances whose entity is gone and despawns Once effects whose emission has ended.
    void Step(ParticleStepWorld TargetWorld);

    // One rendered frame of FrameDeltaSec game time: counts the particles every emitter starts (continuous emission
    // and pending bursts) and removes detached instances whose particles have all ended. FrameDeltaSec <= 0 (paused)
    // starts nothing and keeps the bursts. Bumps ParticleInstances::FrameSerial.
    static void AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec);

    // Counts the renderer read back (keys it does not list count 0).
    static void SetLiveParticleCounts(ParticleInstances& Instances, std::span<const ParticleLiveCount> Counts);

    // Drops every instance (scene load; World::Clear drops the requests). Loaded effect files stay.
    static void Clear(ParticleInstances& Instances);

    [[nodiscard]] core::Json Inspect(const ParticleInstances& Instances) const;

private:
    void RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    // Counter naming new emitter keys (never reused, also across scene loads).
    u64 RenderKeyTotal = 0;
    // Effects that went over max_instances (warned once each).
    std::set<std::string, std::less<>> OverfullEffects;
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
