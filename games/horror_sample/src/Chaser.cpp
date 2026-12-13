#include "plana/games/horror_sample/Chaser.h"

#include <cmath>
#include <optional>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using AppearWorld = gameplay::GameWorld<
    world::Reads<KeyRingComponent, ChaserStartComponent, ChaserComponent, world::TransformComponent>,
    world::Writes<>>;
using ChaseWorld = gameplay::GameWorld<
    world::Reads<ChaserComponent, gameplay::PlayerComponent, world::TransformComponent>,
    world::Writes<physics::CharacterMoveInputComponent>>;
using CatchWorld = gameplay::GameWorld<
    world::Reads<ChaserComponent, gameplay::PlayerComponent, world::TransformComponent>,
    world::Writes<>,
    world::Sends<gameplay::GameStateChangeRequest>>;
using RestartWorld = gameplay::
    GameWorld<world::Reads<world::FixedTime>, world::Writes<ChaserComponent>, world::Sends<gameplay::SceneLoadRequest>>;

// Where each player's character stands.
template <typename WorldType>
[[nodiscard]] std::optional<core::WorldPosition64> NearestPlayerCharacter(
    WorldType& WorldRef,
    const core::WorldPosition64& From
) {
    std::optional<core::WorldPosition64> Nearest;
    WorldRef.template Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/,
                                                          const gameplay::PlayerComponent& Player) {
        const auto* Transform =
            WorldRef.template TryGet<world::TransformComponent>(WorldRef.Resolve(Player.Controlled));
        if (Transform != nullptr && (!Nearest || From.DistanceTo(Transform->Position) < From.DistanceTo(*Nearest))) {
            Nearest = Transform->Position;
        }
    });
    return Nearest;
}

// The chaser comes the first time anyone carries a key, at the ChaserStart marker.
void ChaserAppears(AppearWorld& WorldRef) {
    bool HasChaser = false;
    WorldRef.Each<ChaserComponent>([&](world::EntityId /*Entity*/, const ChaserComponent& /*Chaser*/) {
        HasChaser = true;
    });
    bool AnyKey = false;
    WorldRef.Each<KeyRingComponent>([&](world::EntityId /*Entity*/, const KeyRingComponent& Ring) {
        AnyKey = AnyKey || !Ring.Keys.empty();
    });
    if (HasChaser || !AnyKey) {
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
            const std::optional<core::WorldPosition64> Target = NearestPlayerCharacter(WorldRef, Transform.Position);
            if (!Target) {
                Move.MoveInput = core::Vec2{0.0f, 0.0f};
                return;
            }
            Move.MoveInput = core::Vec2{0.0f, 1.0f};
            Move.ReferenceYawRad = YawToward(Transform.Position, *Target);
            Move.MoveSpeedMps = Chaser.WalkSpeedMps;
        }
    );
}

// A chaser within reach of a player character ends the round.
void Catch(CatchWorld& WorldRef) {
    bool Caught = false;
    WorldRef.Each<ChaserComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const ChaserComponent& Chaser, const world::TransformComponent& Transform) {
            const std::optional<core::WorldPosition64> Target = NearestPlayerCharacter(WorldRef, Transform.Position);
            Caught = Caught || (Target && IsCatching(Chaser, Transform.Position, *Target));
        }
    );
    if (Caught) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Caught));
    }
}

// After the caught pause the scene starts again, back in Playing.
void RestartAfterCatch(RestartWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    bool Restart = false;
    WorldRef.Each<ChaserComponent>([&](world::EntityId /*Entity*/, ChaserComponent& Chaser) {
        Restart = AdvanceRestartTimer(Chaser, DeltaSec) || Restart;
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
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserComponent>(
            "Chaser",
            "Horror sample chaser: walks straight at the nearest player character and catches within CatchDistanceM."
        )
            .Field("WalkSpeedMps", &ChaserComponent::WalkSpeedMps)
            .AtLeast(0.0)
            .Field("CatchDistanceM", &ChaserComponent::CatchDistanceM)
            .AtLeast(0.0)
            .Field("RestartDelaySec", &ChaserComponent::RestartDelaySec)
            .AtLeast(0.0)
            .Field("SinceCatchSec", &ChaserComponent::SinceCatchSec, StateFlags)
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

bool AdvanceRestartTimer(ChaserComponent& Chaser, const f32 DeltaSec) {
    Chaser.SinceCatchSec += DeltaSec;
    return Chaser.SinceCatchSec >= Chaser.RestartDelaySec;
}

void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ChaserStartComponent>();
    Components.RegisterComponent<ChaserComponent>();
}

core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after this tick's pickups: the chaser enters at the next sync point.
    world::SystemPlacement Appear{};
    Appear.Name = "horror_sample.chaser_appears";
    Appear.Stage = world::SystemStage::PostPhysics;
    Appear.After = {"horror_sample.pick_up_keys"};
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
