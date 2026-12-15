#include "plana/games/horror_sample/Chaser.h"

#include <array>
#include <cmath>
#include <optional>

#include "plana/ai/Behavior.h"
#include "plana/ai/Navigation.h"
#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/games/horror_sample/Checkpoints.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/games/horror_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using AppearWorld = gameplay::GameWorld<
    world::Reads<KeyPickedUpMessage, ChaserStartComponent, ChaserComponent, world::TransformComponent>,
    world::Writes<world::SequencePlayerComponent>,
    world::Sends<world::SequencePlayRequest>>;
using SteerWorld = gameplay::GameWorld<
    world::Reads<
        ai::AiControllerComponent,
        ChaserStartComponent,
        world::SequencePlayerRuntimeComponent,
        ChaserPatrolPointComponent,
        world::TransformComponent,
        ai::BehaviorRuntimeComponent,
        ai::PerceptionRuntimeComponent,
        ai::NavigationAgentRuntimeComponent>,
    world::Writes<ChaserComponent, physics::CharacterMoveInputComponent>,
    world::Sends<ai::NavigationMoveRequest>>;
using OpenDoorsWorld = gameplay::GameWorld<
    world::Reads<
        ai::AiControllerComponent,
        ChaserComponent,
        DoorComponent,
        HidingSpotComponent,
        world::TransformComponent,
        ai::NavigationAgentRuntimeComponent,
        gameplay::GamePhysics>,
    world::Writes<DoorBlocksChaserMessage>>;
using CatchWorld = gameplay::GameWorld<
    world::Reads<
        ai::AiControllerComponent,
        ChaserComponent,
        gameplay::PlayerComponent,
        world::TransformComponent,
        ai::PerceptionRuntimeComponent>,
    world::Writes<PlayerCaughtMessage>>;
using RestartWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, CheckpointResource>,
    world::Writes<ChaserComponent>,
    world::Sends<gameplay::SceneLoadRequest, gameplay::LoadGameRequest>>;

struct PlayerCharacter {
    world::EntityId Entity{};
    core::WorldPosition64 Position{};
};

[[nodiscard]] std::optional<PlayerCharacter> NearestPlayerCharacter(
    CatchWorld& WorldRef,
    const core::WorldPosition64& From
) {
    std::optional<PlayerCharacter> Nearest;
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = WorldRef.Resolve(Player.Controlled);
        const auto* Transform = WorldRef.TryGet<world::TransformComponent>(Character);
        if (Transform != nullptr &&
            (!Nearest || From.DistanceTo(Transform->Position) < From.DistanceTo(Nearest->Position))) {
            Nearest = PlayerCharacter{.Entity = Character, .Position = Transform->Position};
        }
    });
    return Nearest;
}

void ChaserAppears(AppearWorld& WorldRef) {
    if (WorldRef.ReadMessages<KeyPickedUpMessage>().empty() || WorldRef.Find<ChaserComponent>().IsValid()) {
        return;
    }
    const world::EntityId Start = WorldRef.Find<ChaserStartComponent>();
    if (!Start.IsValid()) {
        return;
    }
    const auto& Place = WorldRef.Get<world::TransformComponent>(Start);
    const world::EntityRef Body = WorldRef.GetCommands().SpawnPrefab(
        prefabs::Chaser(),
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation, .Name = "Chaser"}
    );
    // The reveal's "Chaser" track moves the body spawned just now, so the marker's player is bound to it here.
    world::SequencePlayerComponent* Reveal = WorldRef.TryGet<world::SequencePlayerComponent>(Start);
    const bool Reveals = Reveal != nullptr;
    if (Reveals) {
        Reveal->Bindings.insert_or_assign("Chaser"_id, Body);
    }
    WorldRef.GetCommands().SpawnPrefab(
        prefabs::ChaserController(),
        world::PrefabSpawnOptions{}
            .SetRootField(&ai::AiControllerComponent::Controlled, Body)
            .SetRootField(&ChaserComponent::WaitsForReveal, Reveals)
    );
    if (Reveals) {
        WorldRef.SendRequest(world::SequencePlayRequest{.Target = WorldRef.MakeRef(Start), .TimeSec = 0.0f});
    }
}

// True while the reveal cutscene on the ChaserStart marker has not played to its end.
[[nodiscard]] bool RevealPlaying(SteerWorld& WorldRef) {
    const auto* Reveal = WorldRef.TryGet<world::SequencePlayerRuntimeComponent>(WorldRef.Find<ChaserStartComponent>());
    return Reveal == nullptr || !Reveal->Started || Reveal->IsRunning();
}

constexpr f64 ChaseRetargetM = 0.5;
constexpr u32 SearchSpotsAround = 4;
constexpr f64 RetargetM = 0.05;
constexpr f64 DoorReachM = 1.0;
constexpr f64 DoorHandleHeightM = 1.0;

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

void SteerChaser(SteerWorld& WorldRef) {
    WorldRef.Each<ai::AiControllerComponent, ChaserComponent>(
        [&](world::EntityId Controller, const ai::AiControllerComponent& Steers, ChaserComponent& Chaser) {
            const world::EntityId Body = WorldRef.Resolve(Steers.Controlled);
            auto* Move = WorldRef.TryGet<physics::CharacterMoveInputComponent>(Body);
            const auto* Transform = WorldRef.TryGet<world::TransformComponent>(Body);
            if (Move == nullptr || Transform == nullptr) {
                return;
            }
            if (Chaser.WaitsForReveal) {
                Chaser.WaitsForReveal = RevealPlaying(WorldRef);
                if (Chaser.WaitsForReveal) {
                    return;
                }
            }
            const auto* Behavior = WorldRef.TryGet<ai::BehaviorRuntimeComponent>(Controller);
            const ChaserState State = ChaserStateOf(Behavior != nullptr ? Behavior->State : core::StringId{});
            if (const auto* Senses = WorldRef.TryGet<ai::PerceptionRuntimeComponent>(Body)) {
                if (WorldRef.Resolve(Senses->Seen).IsValid()) {
                    Chaser.LastKnownPosition = Senses->SeenPosition;
                } else if (Senses->HeardLevelFraction > 0.0f) {
                    Chaser.LastKnownPosition = Senses->HeardPosition;
                }
            }
            Move->MoveSpeedMps = ChaserSpeedMps(Chaser, State);

            const auto* Walk = WorldRef.TryGet<ai::NavigationAgentRuntimeComponent>(Body);
            const bool Walking = Walk != nullptr && Walk->Status != ai::NavigationAgentStatus::Idle;
            core::WorldPosition64 Destination = Chaser.LastKnownPosition;
            f64 ToleranceM = State == ChaserState::Chase ? ChaseRetargetM : RetargetM;
            const bool AtSpot = HasArrivedAt(Walk, SearchSpotPosition(Chaser, Chaser.SearchSpot));
            Chaser.SearchSpot = NextSearchSpot(State, Chaser.SearchSpot, AtSpot);
            if (State == ChaserState::Search) {
                Destination = SearchSpotPosition(Chaser, Chaser.SearchSpot);
            }
            if (State == ChaserState::Patrol) {
                world::EntityId Stop = WorldRef.Resolve(Chaser.PatrolStop);
                if (!Stop.IsValid()) {
                    Stop = NearestPatrolStop(WorldRef, Transform->Position);
                }
                const auto* StopPlace = WorldRef.TryGet<world::TransformComponent>(Stop);
                if (StopPlace == nullptr) {
                    return;
                }
                const bool AtStop = HasArrivedAt(Walk, StopPlace->Position);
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
                    ai::NavigationMoveRequest{.Agent = WorldRef.MakeRef(Body), .Destination = Destination}
                );
            }
        }
    );
}

[[nodiscard]] bool ShutsHidingSpot(OpenDoorsWorld& WorldRef, world::EntityId Door) {
    bool Shuts = false;
    WorldRef.Each<HidingSpotComponent>([&](world::EntityId /*Entity*/, const HidingSpotComponent& Spot) {
        Shuts = Shuts || WorldRef.Resolve(Spot.Door) == Door;
    });
    return Shuts;
}

void ChaserOpensDoors(OpenDoorsWorld& WorldRef) {
    const gameplay::GamePhysics& Physics = WorldRef.GetResource<gameplay::GamePhysics>();
    const KeyRingComponent NoKeys{};
    WorldRef.Each<ai::AiControllerComponent, ChaserComponent>([&](world::EntityId /*Controller*/,
                                                                  const ai::AiControllerComponent& Steers,
                                                                  const ChaserComponent& /*Chaser*/) {
        const world::EntityId Body = WorldRef.Resolve(Steers.Controlled);
        const auto* Transform = WorldRef.TryGet<world::TransformComponent>(Body);
        const auto* Walk = WorldRef.TryGet<ai::NavigationAgentRuntimeComponent>(Body);
        if (Transform == nullptr || Walk == nullptr || Walk->Status != ai::NavigationAgentStatus::Moving ||
            Walk->NextCorner >= Walk->Corners.size()) {
            return;
        }
        const core::Vec3& Corner = Walk->Corners[Walk->NextCorner];
        const core::Vec3 Toward{
            static_cast<f32>(static_cast<f64>(Corner.x) - Transform->Position.X),
            0.0f,
            static_cast<f32>(static_cast<f64>(Corner.z) - Transform->Position.Z)
        };
        if (glm::length(Toward) <= 0.0f) {
            return;
        }
        const physics::RaycastHit Hit = Physics.RaycastClosest({
            .Origin = {Transform->Position.X, Transform->Position.Y + DoorHandleHeightM, Transform->Position.Z},
            .Direction = glm::normalize(Toward),
            .MaxDistance = DoorReachM,
            .IgnoreEntity1 = Body,
        });
        const auto* Door = Hit.Hit ? WorldRef.TryGet<DoorComponent>(Hit.Entity) : nullptr;
        if (Door != nullptr && !Door->Open && CanOperateDoor(*Door, NoKeys) && !ShutsHidingSpot(WorldRef, Hit.Entity)) {
            WorldRef.WriteMessage(
                DoorBlocksChaserMessage{.Chaser = WorldRef.MakeRef(Body), .Door = WorldRef.MakeRef(Hit.Entity)}
            );
        }
    });
}

void Catch(CatchWorld& WorldRef) {
    WorldRef.Each<ai::AiControllerComponent, ChaserComponent>(
        [&](world::EntityId /*Controller*/, const ai::AiControllerComponent& Steers, const ChaserComponent& Chaser) {
            const world::EntityId Body = WorldRef.Resolve(Steers.Controlled);
            const auto* Transform = WorldRef.TryGet<world::TransformComponent>(Body);
            if (Transform == nullptr) {
                return;
            }
            const std::optional<PlayerCharacter> Target = NearestPlayerCharacter(WorldRef, Transform->Position);
            const auto* Senses = WorldRef.TryGet<ai::PerceptionRuntimeComponent>(Body);
            const bool Sees = Target && Senses != nullptr && WorldRef.Resolve(Senses->Seen) == Target->Entity;
            if (Target && IsCatching(Chaser, Transform->Position, Target->Position, Sees)) {
                WorldRef.WriteMessage(
                    PlayerCaughtMessage{.Chaser = WorldRef.MakeRef(Body), .Character = WorldRef.MakeRef(Target->Entity)}
                );
            }
        }
    );
}

void RestartAfterCatch(RestartWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    bool Restart = false;
    WorldRef.Each<ChaserComponent>([&](world::EntityId /*Entity*/, ChaserComponent& Chaser) {
        Restart = Chaser.RestartTimer.Tick(DeltaSec) || Restart;
    });
    if (!Restart) {
        return;
    }
    if (WorldRef.GetResource<CheckpointResource>().Reached) {
        WorldRef.SendRequest(gameplay::LoadGameRequest{.Slot = CheckpointSlot});
    } else {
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
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Transient | core::FieldFlags::ReadOnly;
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
            .Field("SearchSpotDistanceM", &ChaserComponent::SearchSpotDistanceM)
            .AtLeast(0.0)
            .Field("RestartTimer", &ChaserComponent::RestartTimer)
            .Field("PatrolStop", &ChaserComponent::PatrolStop, StateFlags)
            .Field("LastKnownPosition", &ChaserComponent::LastKnownPosition, StateFlags)
            .Field("SearchSpot", &ChaserComponent::SearchSpot, StateFlags)
            .Field("WaitsForReveal", &ChaserComponent::WaitsForReveal, StateFlags)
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

core::WorldPosition64 SearchSpotPosition(const ChaserComponent& Chaser, u32 Spot) {
    if (Spot == 0u) {
        return Chaser.LastKnownPosition;
    }
    static constexpr std::array<core::Vec3, SearchSpotsAround> Directions{
        core::Axis::Forward,
        core::Axis::Right,
        -core::Axis::Forward,
        -core::Axis::Right,
    };
    const core::Vec3 Offset = Directions[(Spot - 1u) % SearchSpotsAround] * Chaser.SearchSpotDistanceM;
    return Chaser.LastKnownPosition.Translated(core::DVec3{Offset});
}

u32 NextSearchSpot(ChaserState State, u32 Spot, bool ArrivedAtSpot) {
    if (State != ChaserState::Search) {
        return 0u;
    }
    return ArrivedAtSpot ? Spot % SearchSpotsAround + 1u : Spot;
}

bool HasArrivedAt(const ai::NavigationAgentRuntimeComponent* Walk, const core::WorldPosition64& Place) {
    return Walk != nullptr && Walk->Status != ai::NavigationAgentStatus::Idle &&
        Walk->Status != ai::NavigationAgentStatus::Moving && Walk->Destination.DistanceTo(Place) <= RetargetM;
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
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.chaser_appears", .Stage = world::SystemStage::PostPhysics},
            ChaserAppears
        );
        !Added) {
        return Added;
    }

    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.steer_chaser", .Stage = world::SystemStage::Input},
            SteerChaser
        );
        !Added) {
        return Added;
    }

    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.chaser_opens_doors", .Stage = world::SystemStage::PrePhysics},
            ChaserOpensDoors
        );
        !Added) {
        return Added;
    }

    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.catch", .Stage = world::SystemStage::PostPhysics},
            Catch
        );
        !Added) {
        return Added;
    }

    return Systems.AddInState(
        HorrorState::Caught,
        {.Name = "horror_sample.restart_after_catch", .Stage = world::SystemStage::PostPhysics},
        RestartAfterCatch
    );
}

}  // namespace plana::games::horror_sample
