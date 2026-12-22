#include "plana/games/horror_sample/Noises.h"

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

void MakeRunningNoise(RunningNoiseWorld& World) {
    World.Each<RunningNoiseComponent, physics::CharacterControllerRuntimeComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const RunningNoiseComponent& Noise,
            const physics::CharacterControllerRuntimeComponent& Character,
            const world::TransformComponent& Transform) {
            if (IsHeardRunning(Noise, Character.HorizontalSpeedMps)) {
                World.SendRequest(
                    ai::NoiseRequest{
                        .Source = World.MakeRef(Entity),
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

void RegisterNoiseSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.make_running_noise",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.camera_rig"}},
        MakeRunningNoise
    );
}

}  // namespace plana::games::horror_sample
