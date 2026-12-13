#include "plana/games/horror_sample/Flow.h"

#include <cmath>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using ReachExitWorld = gameplay::GameWorld<
    world::Reads<ExitZoneComponent, gameplay::PlayerComponent, world::TransformComponent>,
    world::Writes<>,
    world::Sends<gameplay::GameStateChangeRequest>>;
using StopWorld = gameplay::GameWorld<world::Reads<>, world::Writes<physics::CharacterMoveInputComponent>>;

// A player character inside an exit zone escapes.
void ReachExit(ReachExitWorld& WorldRef) {
    bool Escaped = false;
    WorldRef.Each<ExitZoneComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const ExitZoneComponent& Zone, const world::TransformComponent& Center) {
            WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/,
                                                         const gameplay::PlayerComponent& Player) {
                const auto* Character = WorldRef.TryGet<world::TransformComponent>(WorldRef.Resolve(Player.Controlled));
                Escaped = Escaped || (Character != nullptr && IsInExitZone(Zone, Center.Position, Character->Position));
            });
        }
    );
    if (Escaped) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Escaped));
    }
}

// Once the round is over nobody walks on: the player's and the chaser's last move input would otherwise stay.
void StopCharacters(StopWorld& WorldRef) {
    WorldRef.Each<physics::CharacterMoveInputComponent>([](world::EntityId /*Entity*/,
                                                           physics::CharacterMoveInputComponent& Move) {
        Move.MoveInput = core::Vec2{0.0f, 0.0f};
    });
}

}  // namespace

const core::TypeDescriptor& ExitZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ExitZoneComponent>(
            "ExitZone",
            "Horror sample escape box around the entity: a player character inside it ends the round as Escaped."
        )
            .Field("HalfExtentsM", &ExitZoneComponent::HalfExtentsM)
            .Build();
    return Descriptor;
}

bool IsInExitZone(
    const ExitZoneComponent& Zone,
    const core::WorldPosition64& Center,
    const core::WorldPosition64& Position
) {
    return std::abs(Position.X - Center.X) <= static_cast<f64>(Zone.HalfExtentsM.x) &&
        std::abs(Position.Y - Center.Y) <= static_cast<f64>(Zone.HalfExtentsM.y) &&
        std::abs(Position.Z - Center.Z) <= static_cast<f64>(Zone.HalfExtentsM.z);
}

void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameState(HorrorState::Playing);
    Components.RegisterComponent<ExitZoneComponent>();
}

core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics: where the player stands after this tick's move.
    world::SystemPlacement Exit{};
    Exit.Name = "horror_sample.reach_exit";
    Exit.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState<ReachExitWorld>(HorrorState::Playing, std::move(Exit), ReachExit);
        !Added) {
        return Added;
    }
    return Systems
        .AddOnExit<StopWorld>(HorrorState::Playing, {.Name = "horror_sample.stop_characters"}, StopCharacters);
}

}  // namespace plana::games::horror_sample
