#include "plana/games/horror_sample/Chaser.h"

#include <array>
#include <cmath>
#include <optional>
#include <span>

#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/games/horror_sample/Checkpoints.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/games/horror_sample/Prefabs.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using SpawnChaserWorld = gameplay::GameWorld<
    world::
        Reads<KeyPickedUpMessage, CheckpointResource, ChaserStartComponent, ChaserComponent, world::TransformComponent>,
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
        navigation::NavigationAgentRuntimeComponent>,
    world::Writes<ChaserComponent, physics::CharacterMoveInputComponent>,
    world::Sends<navigation::NavigationMoveRequest>>;
using OpenDoorsWorld = gameplay::GameWorld<
    world::Reads<
        ai::AiControllerComponent,
        ChaserComponent,
        DoorComponent,
        HidingSpotComponent,
        world::TransformComponent,
        navigation::NavigationAgentRuntimeComponent,
        gameplay::GamePhysics>,
    world::Writes<>,
    world::Sends<gameplay::InteractRequest>>;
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
    CatchWorld& World,
    const core::WorldPosition64& From
) {
    std::optional<PlayerCharacter> Nearest;
    World.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = World.Resolve(Player.Controlled);
        const auto* Transform = World.TryGet<world::TransformComponent>(Character);
        if (Transform != nullptr &&
            (!Nearest || From.DistanceTo(Transform->Position) < From.DistanceTo(Nearest->Position))) {
            Nearest = PlayerCharacter{.Entity = Character, .Position = Transform->Position};
        }
    });
    return Nearest;
}

// The first key brings it, with the reveal. A loaded checkpoint has no chaser and brings it back here, without one:
// where it stood may be too close to a player who starts over.
void SpawnChaser(SpawnChaserWorld& World) {
    const bool FirstKeyTaken = !World.ReadMessages<KeyPickedUpMessage>().empty();
    if ((!FirstKeyTaken && !World.GetResource<CheckpointResource>().Reached) ||
        World.Find<ChaserComponent>().IsValid()) {
        return;
    }
    const world::EntityId Start = World.Find<ChaserStartComponent>();
    if (!Start.IsValid()) {
        return;
    }
    const auto& Place = World.Get<world::TransformComponent>(Start);
    const world::EntityRef Body = World.GetCommands().SpawnPrefab(
        prefabs::Chaser(),
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation, .Name = "Chaser"}
    );
    // The reveal's "Chaser" track moves the body spawned just now, so the marker's player is bound to it here.
    world::SequencePlayerComponent* Reveal = World.TryGet<world::SequencePlayerComponent>(Start);
    const bool Reveals = FirstKeyTaken && Reveal != nullptr;
    if (Reveals) {
        Reveal->Bindings.insert_or_assign("Chaser"_id, Body);
    }
    World.GetCommands().SpawnPrefab(
        prefabs::ChaserController(),
        world::PrefabSpawnOptions{}
            .SetRootField(&ai::AiControllerComponent::Controlled, Body)
            .SetRootField(&ChaserComponent::WaitsForReveal, Reveals)
    );
    if (Reveals) {
        World.SendRequest(world::SequencePlayRequest{.Target = World.MakeRef(Start), .TimeSec = 0.0f});
    }
}

// True while the reveal cutscene on the ChaserStart marker has not played to its end.
[[nodiscard]] bool RevealPlaying(SteerWorld& World) {
    const auto* Reveal = World.TryGet<world::SequencePlayerRuntimeComponent>(World.Find<ChaserStartComponent>());
    return Reveal == nullptr || !Reveal->Started || Reveal->IsRunning();
}

constexpr u32 SearchSpotsAround = 4;

[[nodiscard]] world::EntityId NearestPatrolStop(SteerWorld& World, const core::WorldPosition64& From) {
    world::EntityId Nearest{};
    f64 NearestM = 0.0;
    World.Each<ChaserPatrolPointComponent, world::TransformComponent>([&](world::EntityId Entity,
                                                                          const ChaserPatrolPointComponent& /*Point*/,
                                                                          const world::TransformComponent& Place) {
        const f64 DistanceM = From.DistanceTo(Place.Position);
        if (!Nearest.IsValid() || DistanceM < NearestM) {
            Nearest = Entity;
            NearestM = DistanceM;
        }
    });
    return Nearest;
}

// What the chaser sees counts more than what it hears; a new sound starts the search over around it.
void UpdateLastKnownPosition(SteerWorld& World, world::EntityId Body, ChaserComponent& Chaser) {
    const auto* Senses = World.TryGet<ai::PerceptionRuntimeComponent>(Body);
    if (Senses == nullptr) {
        return;
    }
    if (World.Resolve(Senses->Seen).IsValid()) {
        Chaser.LastKnownPosition = Senses->SeenPosition;
    } else if (Senses->HeardLevelFraction > 0.0f && Chaser.LastKnownPosition != Senses->HeardPosition) {
        Chaser.LastKnownPosition = Senses->HeardPosition;
        Chaser.SearchSpot = 0;
    }
}

// Goes on to the next stop once the walk to this one has ended. Empty when the level has no patrol stop.
[[nodiscard]] std::optional<core::WorldPosition64> UpdatePatrolStop(
    SteerWorld& World,
    const core::WorldPosition64& From,
    const navigation::NavigationAgentRuntimeComponent* Walk,
    ChaserComponent& Chaser
) {
    world::EntityId Stop = World.Resolve(Chaser.PatrolStop);
    if (!Stop.IsValid()) {
        Stop = NearestPatrolStop(World, From);
    }
    const auto* Place = World.TryGet<world::TransformComponent>(Stop);
    if (Place != nullptr && HasWalkEndedAt(Chaser, Walk, Place->Position)) {
        const auto* Point = World.TryGet<ChaserPatrolPointComponent>(Stop);
        const world::EntityId Next = Point != nullptr ? World.Resolve(Point->Next) : world::EntityId{};
        if (Next.IsValid()) {
            Stop = Next;
            Place = World.TryGet<world::TransformComponent>(Stop);
        }
    }
    if (Place == nullptr) {
        return std::nullopt;
    }
    Chaser.PatrolStop = World.MakeRef(Stop);
    return Place->Position;
}

void SteerChaser(SteerWorld& World) {
    World.Each<ai::AiControllerComponent, ChaserComponent>(
        [&](world::EntityId Controller, const ai::AiControllerComponent& Steers, ChaserComponent& Chaser) {
            const world::EntityId Body = World.Resolve(Steers.Controlled);
            auto* Move = World.TryGet<physics::CharacterMoveInputComponent>(Body);
            const auto* Transform = World.TryGet<world::TransformComponent>(Body);
            if (Move == nullptr || Transform == nullptr) {
                return;
            }
            Chaser.WaitsForReveal = Chaser.WaitsForReveal && RevealPlaying(World);
            if (Chaser.WaitsForReveal) {
                return;
            }
            const auto* Behavior = World.TryGet<ai::BehaviorRuntimeComponent>(Controller);
            const ChaserState State = ChaserStateOf(Behavior != nullptr ? Behavior->State : core::StringId{});
            const auto* Walk = World.TryGet<navigation::NavigationAgentRuntimeComponent>(Body);
            Move->MoveSpeedMps = ChaserSpeedMps(Chaser, State);
            UpdateLastKnownPosition(World, Body, Chaser);
            const bool AtSpot = HasWalkEndedAt(Chaser, Walk, SearchSpotPosition(Chaser, Chaser.SearchSpot));
            Chaser.SearchSpot = NextSearchSpot(State, Chaser.SearchSpot, AtSpot);

            std::optional<core::WorldPosition64> Destination;
            switch (State) {
                case ChaserState::Chase:
                    Destination = Chaser.LastKnownPosition;
                    break;
                case ChaserState::Search:
                    Destination = SearchSpotPosition(Chaser, Chaser.SearchSpot);
                    break;
                case ChaserState::Patrol:
                    Destination = UpdatePatrolStop(World, Transform->Position, Walk, Chaser);
                    break;
            }
            if (!Destination) {
                return;
            }
            const f64 ToleranceM = State == ChaserState::Chase ? Chaser.ChaseRetargetM : Chaser.RetargetM;
            const bool WalksThere = Walk != nullptr && Walk->Status != navigation::NavigationAgentStatus::Idle &&
                Walk->Destination.DistanceTo(*Destination) <= ToleranceM;
            if (!WalksThere) {
                World.SendRequest(
                    navigation::NavigationMoveRequest{.Agent = World.MakeRef(Body), .Destination = *Destination}
                );
            }
        }
    );
}

[[nodiscard]] bool ShutsHidingSpot(OpenDoorsWorld& World, world::EntityId Door) {
    bool Shuts = false;
    World.Each<HidingSpotComponent>([&](world::EntityId /*Entity*/, const HidingSpotComponent& Spot) {
        Shuts = Shuts || World.Resolve(Spot.Door) == Door;
    });
    return Shuts;
}

void OpenDoorsForChaser(OpenDoorsWorld& World) {
    const gameplay::GamePhysics& Physics = World.GetResource<gameplay::GamePhysics>();
    const KeyRingComponent NoKeys{};
    World.Each<ai::AiControllerComponent, ChaserComponent>([&](world::EntityId /*Controller*/,
                                                               const ai::AiControllerComponent& Steers,
                                                               const ChaserComponent& Chaser) {
        const world::EntityId Body = World.Resolve(Steers.Controlled);
        const auto* Transform = World.TryGet<world::TransformComponent>(Body);
        const auto* Walk = World.TryGet<navigation::NavigationAgentRuntimeComponent>(Body);
        if (Transform == nullptr || Walk == nullptr || Walk->Status != navigation::NavigationAgentStatus::Moving ||
            Walk->NextCorner >= Walk->Corners.size()) {
            return;
        }
        const core::Vec3 Offset{Walk->Corners[Walk->NextCorner].OffsetFrom(Transform->Position)};
        const core::Vec3 Toward{Offset.x, 0.0f, Offset.z};
        if (glm::length(Toward) <= 0.0f) {
            return;
        }
        const physics::RaycastHit Hit = Physics.RaycastClosest({
            .Origin = {Transform->Position.X, Transform->Position.Y + Chaser.DoorHandleHeightM, Transform->Position.Z},
            .Direction = glm::normalize(Toward),
            .MaxDistance = Chaser.DoorReachM,
            .Filter = {.IgnoreEntities = std::span<const world::EntityId>(&Body, 1u)},
        });
        const auto* Door = Hit.Hit ? World.TryGet<DoorComponent>(Hit.Entity) : nullptr;
        if (Door != nullptr && !Door->Open && CanOperateDoor(*Door, NoKeys) && !ShutsHidingSpot(World, Hit.Entity)) {
            World.SendRequest(
                gameplay::InteractRequest{
                    .Interactor = World.MakeRef(Body),
                    .Target = World.MakeRef(Hit.Entity),
                    .Action = OpenDoorAction,
                }
            );
        }
    });
}

void CatchPlayer(CatchWorld& World) {
    World.Each<ai::AiControllerComponent, ChaserComponent>(
        [&](world::EntityId /*Controller*/, const ai::AiControllerComponent& Steers, const ChaserComponent& Chaser) {
            const world::EntityId Body = World.Resolve(Steers.Controlled);
            const auto* Transform = World.TryGet<world::TransformComponent>(Body);
            if (Transform == nullptr) {
                return;
            }
            const std::optional<PlayerCharacter> Target = NearestPlayerCharacter(World, Transform->Position);
            const auto* Senses = World.TryGet<ai::PerceptionRuntimeComponent>(Body);
            const bool Sees = Target && Senses != nullptr && World.Resolve(Senses->Seen) == Target->Entity;
            if (Target && IsCatching(Chaser, Transform->Position, Target->Position, Sees)) {
                World.WriteMessage(
                    PlayerCaughtMessage{.Chaser = World.MakeRef(Body), .Character = World.MakeRef(Target->Entity)}
                );
            }
        }
    );
}

void RestartAfterCatch(RestartWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    bool Restart = false;
    World.Each<ChaserComponent>([&](world::EntityId /*Entity*/, ChaserComponent& Chaser) {
        Restart = Chaser.RestartTimer.Tick(DeltaSec) || Restart;
    });
    if (!Restart) {
        return;
    }
    if (World.GetResource<CheckpointResource>().Reached) {
        World.SendRequest(gameplay::LoadGameRequest{.Slot = CheckpointSlot});
    } else {
        World.SendRequest(gameplay::SceneLoadRequest{.NextState = gameplay::GameStateName(HorrorState::Playing)});
    }
}

}  // namespace

const core::TypeDescriptor& ChaserStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserStartComponent>("Horror sample marker where the chaser appears.").Build();
    return Descriptor;
}

const core::TypeDescriptor& ChaserPatrolPointComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserPatrolPointComponent>(
            "Horror sample marker: a stop of the chaser's patrol and the stop after it."
        )
            .Field("Next", &ChaserPatrolPointComponent::Next)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ChaserComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ChaserComponent>(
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
            .Field("ChaseRetargetM", &ChaserComponent::ChaseRetargetM)
            .Describe("Chasing: how far the target may move from the walk's destination before a new walk starts.")
            .AtLeast(0.0)
            .Field("RetargetM", &ChaserComponent::RetargetM)
            .Describe(
                "Patrolling or searching: how far the destination may move before a new walk starts, and how close "
                "to a place an ended walk's destination must be to count as a walk there."
            )
            .AtLeast(0.0)
            .Field("DoorReachM", &ChaserComponent::DoorReachM)
            .Describe("How far ahead along its path the chaser finds a closed door to open.")
            .AtLeast(0.0)
            .Field("DoorHandleHeightM", &ChaserComponent::DoorHandleHeightM)
            .Describe("Height above the body's origin of the ray that looks for a door.")
            .Field("RestartTimer", &ChaserComponent::RestartTimer)
            .Field("PatrolStop", &ChaserComponent::PatrolStop)
            .ReadOnlyNotSaved()
            .Field("LastKnownPosition", &ChaserComponent::LastKnownPosition)
            .ReadOnlyNotSaved()
            .Field("SearchSpot", &ChaserComponent::SearchSpot)
            .ReadOnlyNotSaved()
            .Field("WaitsForReveal", &ChaserComponent::WaitsForReveal)
            .ReadOnlyNotSaved()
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

bool HasWalkEndedAt(
    const ChaserComponent& Chaser,
    const navigation::NavigationAgentRuntimeComponent* Walk,
    const core::WorldPosition64& Place
) {
    return Walk != nullptr && Walk->Status != navigation::NavigationAgentStatus::Idle &&
        Walk->Status != navigation::NavigationAgentStatus::Moving &&
        Walk->Destination.DistanceTo(Place) <= Chaser.RetargetM;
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

void RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.spawn_chaser", .Stage = world::SystemStage::Gameplay},
        SpawnChaser
    );

    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.steer_chaser",
         .Stage = world::SystemStage::Input,
         .After = {"horror_sample.apply_player_character_input"}},
        SteerChaser
    );

    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.open_doors_for_chaser", .Stage = world::SystemStage::PrePhysics},
        OpenDoorsForChaser
    );

    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.catch_player", .Stage = world::SystemStage::Gameplay},
        CatchPlayer
    );

    Systems.AddInState(
        HorrorState::Caught,
        {.Name = "horror_sample.restart_after_catch", .Stage = world::SystemStage::Gameplay},
        RestartAfterCatch
    );
}

}  // namespace plana::games::horror_sample
