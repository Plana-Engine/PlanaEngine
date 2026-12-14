#include "plana/games/horror_sample/Noises.h"

#include <utility>

#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using RunningNoiseWorld = gameplay::GameWorld<
    world::Reads<RunningNoiseComponent, physics::CharacterControllerRuntimeComponent, world::TransformComponent>,
    world::Writes<>,
    world::Sends<ai::NoiseRequest>>;

// Every running character is heard where it is this tick.
void MakeRunningNoise(RunningNoiseWorld& WorldRef) {
    WorldRef.Each<RunningNoiseComponent, physics::CharacterControllerRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const RunningNoiseComponent& Noise,
            const physics::CharacterControllerRuntimeComponent& Character,
            const world::TransformComponent& Transform) {
            if (IsHeardRunning(Noise, Character.HorizontalSpeedMps)) {
                WorldRef.SendRequest(
                    ai::NoiseRequest{
                        .Source = WorldRef.MakeRef(Entity),
                        .Position = Transform.Position,
                        .RangeM = Noise.RangeM
                    }
                );
            }
        }
    );
}

}  // namespace

const core::TypeDescriptor& RunningNoiseComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RunningNoiseComponent>(
            "RunningNoise",
            "Horror sample: the character is heard (ai::NoiseRequest) while it moves at MinSpeedMps or faster."
        )
            .Field("MinSpeedMps", &RunningNoiseComponent::MinSpeedMps)
            .AtLeast(0.0)
            .Field("RangeM", &RunningNoiseComponent::RangeM)
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

bool IsHeardRunning(const RunningNoiseComponent& Noise, f32 SpeedMps) {
    return SpeedMps >= Noise.MinSpeedMps;
}

void RegisterNoiseComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<RunningNoiseComponent>();
}

core::Result<void> RegisterNoiseSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, where the characters stand after this tick's moves; the chaser hears it next tick (ai.perceive).
    world::SystemPlacement Running{};
    Running.Name = "horror_sample.running_noise";
    Running.Stage = world::SystemStage::PostPhysics;
    return Systems.AddInState(HorrorState::Playing, std::move(Running), MakeRunningNoise);
}

}  // namespace plana::games::horror_sample
