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

using ParticleStepWorld = world::SystemWorld<
    world::Reads<world::FixedTime, world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<ParticleInstances, ParticleEffectRuntimeComponent>,
    world::Sends<>,
    world::Takes<ParticleBurstRequest>>;

class ParticleSimulation {
public:
    static constexpr std::string_view ServiceName = "ParticleSimulation";

    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    void Step(ParticleStepWorld TargetWorld);

    static void AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec);

    static void SetLiveParticleCounts(ParticleInstances& Instances, std::span<const ParticleLiveCount> Counts);

    static void Clear(ParticleInstances& Instances);

    [[nodiscard]] core::Json Inspect(const ParticleInstances& Instances) const;

private:
    // Takes the effect file's current description; true when the file changed since the instance read it and the
    // instance started again.
    [[nodiscard]] bool RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    u64 RenderKeyTotal = 0;
    std::set<std::string, std::less<>> OverfullEffects;
};

[[nodiscard]] core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    ParticleSimulation& Particles
);

}  // namespace plana::particles
