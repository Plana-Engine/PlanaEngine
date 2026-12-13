#include "plana/games/horror_sample/Chaser.h"

#include <cmath>
#include <optional>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/games/horror_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using AppearWorld = gameplay::GameWorld<
    world::Reads<KeyPickedUpMessage, ChaserStartComponent, ChaserComponent, world::TransformComponent>,
    world::Writes<>>;
using ChaseWorld = gameplay::GameWorld<
    world::Reads<ChaserComponent, gameplay::PlayerComponent, world::TransformComponent>,
    world::Writes<physics::CharacterMoveInputComponent>>;
using CatchWorld = gameplay::GameWorld<
    world::Reads<ChaserComponent, gameplay::PlayerComponent, world::TransformComponent>,
    world::Writes<PlayerCaughtMessage>>;
using FootstepWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, physics::CharacterMoveInputComponent>,
    world::Writes<ChaserComponent>,
    world::Sends<world::SoundPlayRequest>>;
using RestartWorld = gameplay::
    GameWorld<world::Reads<world::FixedTime>, world::Writes<ChaserComponent>, world::Sends<gameplay::SceneLoadRequest>>;

struct PlayerCharacter {
    world::EntityId Entity{};
    core::WorldPosition64 Position{};
};

// The player character nearest to From.
template <typename WorldType>
[[nodiscard]] std::optional<PlayerCharacter> NearestPlayerCharacter(
    WorldType& WorldRef,
    const core::WorldPosition64& From
) {
    std::optional<PlayerCharacter> Nearest;
    WorldRef.template Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/,
                                                          const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = WorldRef.Resolve(Player.Controlled);
        const auto* Transform = WorldRef.template TryGet<world::TransformComponent>(Character);
        if (Transform != nullptr &&
            (!Nearest || From.DistanceTo(Transform->Position) < From.DistanceTo(Nearest->Position))) {
            Nearest = PlayerCharacter{.Entity = Character, .Position = Transform->Position};
        }
    });
    return Nearest;
}

// The chaser comes with the first key picked up, at the ChaserStart marker.
void ChaserAppears(AppearWorld& WorldRef) {
    if (WorldRef.ReadMessages<KeyPickedUpMessage>().empty()) {
        return;
    }
    bool HasChaser = false;
    WorldRef.Each<ChaserComponent>([&](world::EntityId /*Entity*/, const ChaserComponent& /*Chaser*/) {
        HasChaser = true;
    });
    if (HasChaser) {
        return;
    }
    WorldRef.Each<ChaserStartComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const ChaserStartComponent& /*Start*/, const world::TransformComponent& Place) {
            if (HasChaser) {
                return;
            }
            HasChaser = true;
            (void)WorldRef.GetCommands().SpawnPrefab(
                prefabs::Chaser(),
                world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation, .Name = "Chaser"}
            );
        }
    );
}

// Each chaser walks straight at the nearest player character.
void Chase(ChaseWorld& WorldRef) {
    WorldRef.Each<ChaserComponent, physics::CharacterMoveInputComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/,
            const ChaserComponent& Chaser,
            physics::CharacterMoveInputComponent& Move,
            const world::TransformComponent& Transform) {
            const std::optional<PlayerCharacter> Target = NearestPlayerCharacter(WorldRef, Transform.Position);
            if (!Target) {
                Move.MoveInput = core::Vec2{0.0f, 0.0f};
                return;
            }
            Move.MoveInput = core::Vec2{0.0f, 1.0f};
            Move.ReferenceYawRad = YawToward(Transform.Position, Target->Position);
            Move.MoveSpeedMps = Chaser.WalkSpeedMps;
        }
    );
}

// A walking chaser is heard: one footstep each time its FootstepTimer runs out.
void ChaserFootsteps(FootstepWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    WorldRef.Each<ChaserComponent, physics::CharacterMoveInputComponent>(
        [&](world::EntityId Entity, ChaserComponent& Chaser, const physics::CharacterMoveInputComponent& Move) {
            const bool Walking = Move.MoveInput != core::Vec2{0.0f, 0.0f};
            if (Walking && Chaser.FootstepTimer.Tick(DeltaSec) && Chaser.FootstepSound.IsSet()) {
                WorldRef.SendRequest(
                    world::SoundPlayRequest{.Sound = Chaser.FootstepSound, .Emitter = WorldRef.MakeRef(Entity)}
                );
            }
        }
    );
}

// A chaser within reach of a player character catches it (the round ends in horror_sample.end_round).
void Catch(CatchWorld& WorldRef) {
    WorldRef.Each<ChaserComponent, world::TransformComponent>([&](world::EntityId Entity,
                                                                  const ChaserComponent& Chaser,
                                                                  const world::TransformComponent& Transform) {
        const std::optional<PlayerCharacter> Target = NearestPlayerCharacter(WorldRef, Transform.Position);
        if (Target && IsCatching(Chaser, Transform.Position, Target->Position)) {
            WorldRef.WriteMessage(
                PlayerCaughtMessage{.Chaser = WorldRef.MakeRef(Entity), .Character = WorldRef.MakeRef(Target->Entity)}
            );
        }
    });
}

// After the caught pause the scene starts again, back in Playing.
void RestartAfterCatch(RestartWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    bool Restart = false;
    WorldRef.Each<ChaserComponent>([&](world::EntityId /*Entity*/, ChaserComponent& Chaser) {
        Restart = Chaser.RestartTimer.Tick(DeltaSec) || Restart;
    });
    if (Restart) {
        WorldRef.SendRequest(gameplay::SceneLoadRequest{.NextState = gameplay::GameStateName(HorrorState::Playing)});
    }
}

}  // namespace

const core::TypeDescriptor& ChaserStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserStartComponent>("ChaserStart", "Horror sample marker where the chaser appears.")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ChaserComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserComponent>(
            "Chaser",
            "Horror sample chaser: walks straight at the nearest player character and catches within CatchDistanceM."
        )
            .Field("WalkSpeedMps", &ChaserComponent::WalkSpeedMps)
            .AtLeast(0.0)
            .Field("CatchDistanceM", &ChaserComponent::CatchDistanceM)
            .AtLeast(0.0)
            .Field("RestartTimer", &ChaserComponent::RestartTimer)
            .Field("FootstepSound", &ChaserComponent::FootstepSound)
            .Field("FootstepTimer", &ChaserComponent::FootstepTimer)
            .Build();
    return Descriptor;
}

core::Radians YawToward(const core::WorldPosition64& From, const core::WorldPosition64& To) {
    const core::Vec3 Direction{static_cast<f32>(To.X - From.X), 0.0f, static_cast<f32>(To.Z - From.Z)};
    return core::Radians{core::YawOf(Direction)};
}

bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition
) {
    const f64 DistanceM = std::hypot(PlayerPosition.X - ChaserPosition.X, PlayerPosition.Z - ChaserPosition.Z);
    return DistanceM <= static_cast<f64>(Chaser.CatchDistanceM);
}

void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ChaserStartComponent>();
    Components.RegisterComponent<ChaserComponent>();
}

core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics; reading KeyPickedUpMessage puts it after horror_sample.pick_up_keys. The chaser enters at the next
    // sync point.
    world::SystemPlacement Appear{};
    Appear.Name = "horror_sample.chaser_appears";
    Appear.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added =
            Systems.AddInState<AppearWorld>(HorrorState::Playing, std::move(Appear), ChaserAppears);
        !Added) {
        return Added;
    }

    // Input, like the player's: the chaser's move input for this tick's physics step.
    world::SystemPlacement ChaseStep{};
    ChaseStep.Name = "horror_sample.chase";
    ChaseStep.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.AddInState<ChaseWorld>(HorrorState::Playing, std::move(ChaseStep), Chase);
        !Added) {
        return Added;
    }

    // Input, after this tick's move input.
    world::SystemPlacement Footsteps{};
    Footsteps.Name = "horror_sample.chaser_footsteps";
    Footsteps.Stage = world::SystemStage::Input;
    Footsteps.After = {"horror_sample.chase"};
    if (core::Result<void> Added =
            Systems.AddInState<FootstepWorld>(HorrorState::Playing, std::move(Footsteps), ChaserFootsteps);
        !Added) {
        return Added;
    }

    // PostPhysics: where everyone stands after this tick's moves.
    world::SystemPlacement CatchStep{};
    CatchStep.Name = "horror_sample.catch";
    CatchStep.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState<CatchWorld>(HorrorState::Playing, std::move(CatchStep), Catch);
        !Added) {
        return Added;
    }

    world::SystemPlacement Restart{};
    Restart.Name = "horror_sample.restart_after_catch";
    Restart.Stage = world::SystemStage::PostPhysics;
    return Systems.AddInState<RestartWorld>(HorrorState::Caught, std::move(Restart), RestartAfterCatch);
}

}  // namespace plana::games::horror_sample
