#pragma once

#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::particles {

// A particle effect file (`.particle.json`, ParticleEffectDescription) played on the entity: it emits along the
// entity's forward (core::Axis::Forward), continuously while enabled and in bursts that game code requests
// (ParticleBurstRequest). Particles are not entities: the GPU simulates them (ParticleSimulation only decides when they
// start), they are visual only (never read by gameplay, physics or the network) and keep flying in world space after
// they leave the entity, also when it is destroyed.
struct ParticleEffectComponent {
    bool Enabled = true;
    // Content path of the effect file (`game://particles/muzzle_flash.particle.json`).
    core::ParticleEffectPath EffectPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Spawning of one emitter of one effect instance. The particles themselves live on the GPU (the renderer keeps
// MaxParticles slots per RenderKey); this side only decides how many start each render frame.
struct ParticleEmitterState {
    // Names the emitter's particle slots in the renderer; a new key starts with no particles.
    u64 RenderKey = 0;
    // Fraction of a particle carried to the next frame by continuous emission.
    f32 SpawnCarry = 0.0f;
    // Emitting time left until the next repeated burst (ParticleEmitterDescription::BurstIntervalSec); 0 = at the
    // next emitting frame.
    f32 NextBurstInSec = 0.0f;
    // Particles ever spawned by this emitter (a key of the random stream, so every spawn draws new values).
    u64 SpawnedTotal = 0;
    // Particles started this render frame (AdvanceFrame).
    u32 FrameSpawnCount = 0;
    // Live particles the renderer last counted (two or three frames old; 0 without graphics).
    u32 LiveParticles = 0;
};

// One playing effect: on an entity (ParticleEffectComponent) or played once at a place (ParticlePlayRequest).
struct ParticleEffectInstance {
    // The entity's Uuid, or a generated one for a played effect.
    core::Uuid Id{};
    core::ParticleEffectPath EffectPath;
    // The loaded file the emitters were resolved from (a hot reload swaps it).
    std::shared_ptr<const ParticleEffectDescription> Source;
    std::vector<ParticleParameterOverride> Overrides;
    // Emitters with the parameters applied, one state each.
    std::vector<ParticleEmitterDescription> Emitters;
    std::vector<ParticleEmitterState> States;
    // Where emission happens and the effect's forward (an entity instance follows its entity every tick).
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    // Game time since the instance started, and since it was detached.
    f32 AgeSec = 0.0f;
    f32 DetachedAgeSec = 0.0f;
    // Bursts of every emitter waiting for the next frame with time passing.
    u32 PendingBursts = 0;
    bool OnEntity = false;
    // Emits continuously (an entity's component is enabled; always true for a played effect, whose emitters stop at
    // their DurationSec).
    bool Enabled = true;
    // The entity (or its ParticleEffect component) is gone: the instance only lets its particles finish.
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] u64 GetSpawnedTotal() const noexcept;
};

// Request (World::SendRequest): play the effect file once at Position along Direction: one burst of every emitter,
// then continuous emission for each emitter's DurationSec. Parameters override the file's named parameters (C++ only;
// not reflected). Missing or invalid files are logged and dropped.
struct ParticlePlayRequest {
    core::ParticleEffectPath EffectPath;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    // Zero = world forward (core::Axis::Forward).
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    std::vector<ParticleParameterOverride> Parameters;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Request (World::SendRequest): one burst of every emitter of the ParticleEffect on Effect, at the entity along its
// forward (a muzzle flash on the gun). Dropped when the entity is gone or its effect is disabled.
struct ParticleBurstRequest {
    world::EntityRef Effect{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Live particle count the renderer read back for one emitter (ParticleEmitterState::RenderKey).
struct ParticleLiveCount {
    u64 RenderKey = 0;
    u32 LiveParticles = 0;
};

// Every particle effect (particles are not entities): effects on entities with a ParticleEffectComponent and effects
// game code plays at a place. The particles themselves are simulated, sorted and drawn on the GPU in game time; this
// class only keeps the instances and decides when and where particles start.
//
// Two steps: Step, in the "particles.step" fixed-tick system, takes the World's ParticlePlayRequest and
// ParticleBurstRequest requests and follows the entities (it only reads their components). AdvanceFrame, once per
// rendered frame with that frame's game time (0 while paused), ages the instances, counts the particles each emitter
// starts this frame and drops finished instances. Particles are visual only: nothing in gameplay, physics or the
// network reads them, and nothing here writes a component, so the instances are a cache outside the simulation state
// that may change per rendered frame (AGENTS.md rules `ecs-state-placement`, `multiplayer-ready`). Live counts the
// renderer read back are telemetry for Inspect only. Not deterministic across machines (the GPU and the frame rate
// decide the particles).
// What ParticleSimulation::Step reads and takes: the effects on entities (read only) and this tick's play and burst
// requests.
using ParticleStepWorld = world::SystemWorld<
    world::Reads<world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<>,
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
    // nothing and keeps the bursts. Bumps GetFrameSerial.
    void AdvanceFrame(f32 FrameDeltaSec);

    // Counts the renderer read back (keys it does not list count 0).
    void SetLiveParticleCounts(std::span<const ParticleLiveCount> Counts);

    // Drops every instance (scene load; World::Clear drops the requests). Loaded effect files stay.
    void Clear();

    [[nodiscard]] const std::map<core::Uuid, ParticleEffectInstance>& GetEntityInstances() const noexcept {
        return EntityInstances;
    }
    [[nodiscard]] const std::vector<ParticleEffectInstance>& GetPlayedInstances() const noexcept {
        return PlayedInstances;
    }
    // Game time of the last AdvanceFrame and how many have run (the renderer simulates each frame once).
    [[nodiscard]] f32 GetFrameDeltaSec() const noexcept {
        return FrameDeltaSec;
    }
    [[nodiscard]] u64 GetFrameSerial() const noexcept {
        return FrameSerial;
    }
    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    void ResolveInstance(ParticleEffectInstance& Instance, std::shared_ptr<const ParticleEffectDescription> Source);
    void RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    std::vector<ParticleEffectInstance> PlayedInstances;
    u64 PlayedTotal = 0;
    u64 RenderKeyTotal = 0;
    u64 FrameSerial = 0;
    f32 FrameDeltaSec = 0.0f;
};

// Seed of the random stream of the particles an emitter starts this frame (the GPU draws particle i of the frame from
// this seed and i).
[[nodiscard]] u32 MakeParticleSpawnSeed(const ParticleEmitterState& State) noexcept;

// The particle systems and service (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   particles.step (Animation): ParticleSimulation::Step, after game systems sent this tick's requests.
//   particles.frame (FrameUpdate): ParticleSimulation::AdvanceFrame with the rendered frame's game time.
// Puts Particles in TargetWorld as an engine service; Particles must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    ParticleSimulation& Particles
);

}  // namespace plana::particles
