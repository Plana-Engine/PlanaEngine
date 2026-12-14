#include "plana/games/horror_sample/Chaser.h"

#include <cmath>
#include <optional>
#include <utility>

#include "plana/ai/Behavior.h"
#include "plana/ai/Navigation.h"
#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/Keys.h"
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
using SteerWorld = gameplay::GameWorld<
    world::Reads<
        ChaserPatrolPointComponent,
        world::TransformComponent,
        ai::BehaviorRuntimeComponent,
        ai::PerceptionRuntimeComponent,
        ai::NavigationAgentRuntimeComponent>,
    world::Writes<ChaserComponent, physics::CharacterMoveInputComponent>,
    world::Sends<ai::NavigationMoveRequest>>;
using OpenDoorsWorld = gameplay::GameWorld<
    world::Reads<
        ChaserComponent,
        DoorComponent,
        HidingSpotComponent,
        world::TransformComponent,
        ai::NavigationAgentRuntimeComponent,
        gameplay::GamePhysics>,
    world::Writes<DoorBlocksChaserMessage>>;
using CatchWorld = gameplay::GameWorld<
    world::Reads<ChaserComponent, gameplay::PlayerComponent, world::TransformComponent, ai::PerceptionRuntimeComponent>,
    world::Writes<PlayerCaughtMessage>>;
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

// How far the destination it walks to may drift before it is sent again: a chased player moves every tick, and a new
// way each tick would only cost path searches.
constexpr f64 ChaseRetargetM = 0.5;
constexpr f64 RetargetM = 0.05;
// How far ahead of the chaser a closed door counts as in its way, at the height of a door handle.
constexpr f64 DoorReachM = 1.0;
constexpr f64 DoorHandleHeightM = 1.0;

// The patrol stop nearest to From; nothing when the scene has none.
[[nodiscard]] world::EntityId NearestPatrolStop(SteerWorld& WorldRef, const core::WorldPosition64& From) {
    world::EntityId Nearest{};
    f64 NearestM = 0.0;
    WorldRef.Each<ChaserPatrolPointComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const ChaserPatrolPointComponent& /*Point*/,
            const world::TransformComponent& Place) {
            const f64 DistanceM = From.DistanceTo(Place.Position);
            if (!Nearest.IsValid() || DistanceM < NearestM) {
                Nearest = Entity;
                NearestM = DistanceM;
            }
        }
    );
    return Nearest;
}

// Each chaser walks where its state sends it: the patrol stops in turn, or where it last saw or heard something.
void SteerChaser(SteerWorld& WorldRef) {
    WorldRef.Each<ChaserComponent, physics::CharacterMoveInputComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            ChaserComponent& Chaser,
            physics::CharacterMoveInputComponent& Move,
            const world::TransformComponent& Transform) {
            const auto* Behavior = WorldRef.TryGet<ai::BehaviorRuntimeComponent>(Entity);
            const ChaserState State = ChaserStateOf(Behavior != nullptr ? Behavior->State : core::StringId{});
            if (const auto* Senses = WorldRef.TryGet<ai::PerceptionRuntimeComponent>(Entity)) {
                if (WorldRef.Resolve(Senses->Seen).IsValid()) {
                    Chaser.LastKnownPosition = Senses->SeenPosition;
                } else if (Senses->HeardLevelFraction > 0.0f) {
                    Chaser.LastKnownPosition = Senses->HeardPosition;
                }
            }
            Move.MoveSpeedMps = ChaserSpeedMps(Chaser, State);

            const auto* Walk = WorldRef.TryGet<ai::NavigationAgentRuntimeComponent>(Entity);
            const bool Walking = Walk != nullptr && Walk->Status != ai::NavigationAgentStatus::Idle;
            core::WorldPosition64 Destination = Chaser.LastKnownPosition;
            f64 ToleranceM = State == ChaserState::Chase ? ChaseRetargetM : RetargetM;
            if (State == ChaserState::Patrol) {
                world::EntityId Stop = WorldRef.Resolve(Chaser.PatrolStop);
                if (!Stop.IsValid()) {
                    Stop = NearestPatrolStop(WorldRef, Transform.Position);
                }
                const auto* StopPlace = WorldRef.TryGet<world::TransformComponent>(Stop);
                if (StopPlace == nullptr) {
                    return;
                }
                const bool AtStop = Walking && Walk->Destination.DistanceTo(StopPlace->Position) <= RetargetM &&
                    Walk->Status != ai::NavigationAgentStatus::Moving;
                if (const auto* Point = WorldRef.TryGet<ChaserPatrolPointComponent>(Stop);
                    AtStop && Point != nullptr && WorldRef.Resolve(Point->Next).IsValid()) {
                    Stop = WorldRef.Resolve(Point->Next);
                    StopPlace = WorldRef.TryGet<world::TransformComponent>(Stop);
                    if (StopPlace == nullptr) {
                        return;
                    }
                }
                Chaser.PatrolStop = WorldRef.MakeRef(Stop);
                Destination = StopPlace->Position;
                ToleranceM = RetargetM;
            }
            if (!Walking || Walk->Destination.DistanceTo(Destination) > ToleranceM) {
                WorldRef.SendRequest(
                    ai::NavigationMoveRequest{.Agent = WorldRef.MakeRef(Entity), .Destination = Destination}
                );
            }
        }
    );
}

// Whether Door shuts a hiding spot: the chaser opens one only when it saw the player hide (Hiding.h).
[[nodiscard]] bool ShutsHidingSpot(OpenDoorsWorld& WorldRef, world::EntityId Door) {
    bool Shuts = false;
    WorldRef.Each<HidingSpotComponent>([&](world::EntityId /*Entity*/, const HidingSpotComponent& Spot) {
        Shuts = Shuts || WorldRef.Resolve(Spot.Door) == Door;
    });
    return Shuts;
}

// A closed door the chaser may open, right in the way it walks, is opened (horror_sample.use_doors); a wardrobe's door
// is not, as its way may end in one.
void ChaserOpensDoors(OpenDoorsWorld& WorldRef) {
    const gameplay::GamePhysics& Physics = WorldRef.GetResource<gameplay::GamePhysics>();
    const KeyRingComponent NoKeys{};
    WorldRef.Each<ChaserComponent, world::TransformComponent>([&](world::EntityId Entity,
                                                                  const ChaserComponent& /*Chaser*/,
                                                                  const world::TransformComponent& Transform) {
        const auto* Walk = WorldRef.TryGet<ai::NavigationAgentRuntimeComponent>(Entity);
        if (Walk == nullptr || Walk->Status != ai::NavigationAgentStatus::Moving ||
            Walk->NextCorner >= Walk->Corners.size()) {
            return;
        }
        const core::Vec3& Corner = Walk->Corners[Walk->NextCorner];
        const core::Vec3 Toward{
            static_cast<f32>(static_cast<f64>(Corner.x) - Transform.Position.X),
            0.0f,
            static_cast<f32>(static_cast<f64>(Corner.z) - Transform.Position.Z)
        };
        if (glm::length(Toward) <= 0.0f) {
            return;
        }
        const physics::RaycastHit Hit = Physics.RaycastClosest({
            .Origin = {Transform.Position.X, Transform.Position.Y + DoorHandleHeightM, Transform.Position.Z},
            .Direction = glm::normalize(Toward),
            .MaxDistance = DoorReachM,
            .IgnoreEntity1 = Entity,
        });
        const auto* Door = Hit.Hit ? WorldRef.TryGet<DoorComponent>(Hit.Entity) : nullptr;
        if (Door != nullptr && !Door->Open && CanOperateDoor(*Door, NoKeys) && !ShutsHidingSpot(WorldRef, Hit.Entity)) {
            WorldRef.WriteMessage(
                DoorBlocksChaserMessage{.Chaser = WorldRef.MakeRef(Entity), .Door = WorldRef.MakeRef(Hit.Entity)}
            );
        }
    });
}

// A chaser that sees a player character within reach catches it (the round ends in horror_sample.end_round).
void Catch(CatchWorld& WorldRef) {
    WorldRef.Each<ChaserComponent, world::TransformComponent>([&](world::EntityId Entity,
                                                                  const ChaserComponent& Chaser,
                                                                  const world::TransformComponent& Transform) {
        const std::optional<PlayerCharacter> Target = NearestPlayerCharacter(WorldRef, Transform.Position);
        const auto* Senses = WorldRef.TryGet<ai::PerceptionRuntimeComponent>(Entity);
        const bool Sees = Target && Senses != nullptr && WorldRef.Resolve(Senses->Seen) == Target->Entity;
        if (Target && IsCatching(Chaser, Transform.Position, Target->Position, Sees)) {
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

const core::TypeDescriptor& ChaserPatrolPointComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserPatrolPointComponent>(
            "ChaserPatrolPoint",
            "Horror sample marker: a stop of the chaser's patrol and the stop after it."
        )
            .Field("Next", &ChaserPatrolPointComponent::Next)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ChaserComponent::DescribeType() {
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserComponent>(
            "Chaser",
            "Horror sample chaser: patrols, chases what it sees and searches where it lost it or heard something "
            "(game://behaviors/chaser.behavior.json); catches within CatchDistanceM."
        )
            .Field("PatrolSpeedMps", &ChaserComponent::PatrolSpeedMps)
            .AtLeast(0.0)
            .Field("ChaseSpeedMps", &ChaserComponent::ChaseSpeedMps)
            .AtLeast(0.0)
            .Field("CatchDistanceM", &ChaserComponent::CatchDistanceM)
            .AtLeast(0.0)
            .Field("RestartTimer", &ChaserComponent::RestartTimer)
            .Field("PatrolStop", &ChaserComponent::PatrolStop, StateFlags)
            .Field("LastKnownPosition", &ChaserComponent::LastKnownPosition, StateFlags)
            .Build();
    return Descriptor;
}

ChaserState ChaserStateOf(core::StringId State) {
    if (State == "chase"_id) {
        return ChaserState::Chase;
    }
    if (State == "search"_id) {
        return ChaserState::Search;
    }
    return ChaserState::Patrol;
}

f32 ChaserSpeedMps(const ChaserComponent& Chaser, ChaserState State) {
    switch (State) {
        case ChaserState::Chase:
            return Chaser.ChaseSpeedMps;
        case ChaserState::Patrol:
        case ChaserState::Search:
            return Chaser.PatrolSpeedMps;
    }
    return Chaser.PatrolSpeedMps;
}

bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition,
    bool SeesPlayer
) {
    if (!SeesPlayer) {
        return false;
    }
    const f64 DistanceM = std::hypot(PlayerPosition.X - ChaserPosition.X, PlayerPosition.Z - ChaserPosition.Z);
    return DistanceM <= static_cast<f64>(Chaser.CatchDistanceM);
}

void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ChaserStartComponent>();
    Components.RegisterComponent<ChaserPatrolPointComponent>();
    Components.RegisterComponent<ChaserComponent>();
}

core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics; reading KeyPickedUpMessage puts it after horror_sample.pick_up_keys. The chaser enters at the next
    // sync point.
    world::SystemPlacement Appear{};
    Appear.Name = "horror_sample.chaser_appears";
    Appear.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState(HorrorState::Playing, std::move(Appear), ChaserAppears); !Added) {
        return Added;
    }

    // Input, like the player's: where the chaser walks and how fast, for ai.follow_paths before this tick's physics
    // step (its state is the one ai.run_behaviors left last tick).
    world::SystemPlacement Steer{};
    Steer.Name = "horror_sample.steer_chaser";
    Steer.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.AddInState(HorrorState::Playing, std::move(Steer), SteerChaser); !Added) {
        return Added;
    }

    // PrePhysics, on the way ai.follow_paths planned: horror_sample.use_doors opens the door in this tick's
    // PostPhysics.
    world::SystemPlacement OpenDoors{};
    OpenDoors.Name = "horror_sample.chaser_opens_doors";
    OpenDoors.Stage = world::SystemStage::PrePhysics;
    if (core::Result<void> Added = Systems.AddInState(HorrorState::Playing, std::move(OpenDoors), ChaserOpensDoors);
        !Added) {
        return Added;
    }

    // PostPhysics: where everyone stands after this tick's moves.
    world::SystemPlacement CatchStep{};
    CatchStep.Name = "horror_sample.catch";
    CatchStep.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState(HorrorState::Playing, std::move(CatchStep), Catch); !Added) {
        return Added;
    }

    world::SystemPlacement Restart{};
    Restart.Name = "horror_sample.restart_after_catch";
    Restart.Stage = world::SystemStage::PostPhysics;
    return Systems.AddInState(HorrorState::Caught, std::move(Restart), RestartAfterCatch);
}

}  // namespace plana::games::horror_sample
