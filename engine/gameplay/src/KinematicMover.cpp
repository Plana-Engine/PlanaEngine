#include "plana/gameplay/KinematicMover.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "GameplayWriteKey.h"
#include "plana/core/Log.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& KinematicMoverComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KinematicMoverComponent>(
            "Moves the entity between poses when the game sends a MoverMoveRequest (doors, lifts, platforms)"
        )
            .MarkMovesEntity()
            .Field("MoveDurationSec", &KinematicMoverComponent::MoveDurationSec)
            .Describe("How long one move takes, whatever its length")
            .AtLeast(0.0f)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& KinematicMoverRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KinematicMoverRuntimeComponent>(
            "Where a kinematic mover rests and the move under way (runtime only)"
        )
            .MarkSavedInGame()
            .Field("RestPosition", &KinematicMoverRuntimeComponent::RestPosition)
            .Field("RestRotation", &KinematicMoverRuntimeComponent::RestRotation)
            .Field("LeftPosition", &KinematicMoverRuntimeComponent::LeftPosition)
            .Field("LeftRotation", &KinematicMoverRuntimeComponent::LeftRotation)
            .Field("FromPosition", &KinematicMoverRuntimeComponent::FromPosition)
            .Field("FromRotation", &KinematicMoverRuntimeComponent::FromRotation)
            .Field("ToPosition", &KinematicMoverRuntimeComponent::ToPosition)
            .Field("ToRotation", &KinematicMoverRuntimeComponent::ToRotation)
            .Field("MoveProgressFraction", &KinematicMoverRuntimeComponent::MoveProgressFraction)
            .Field("Moving", &KinematicMoverRuntimeComponent::Moving)
            .Field("HasRest", &KinematicMoverRuntimeComponent::HasRest)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MoverMoveRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MoverMoveRequest>("Moves a kinematic mover to an offset from its rest pose")
            .Field("Mover", &MoverMoveRequest::Mover)
            .Describe("Uuid of the KinematicMover entity")
            .Field("OffsetM", &MoverMoveRequest::OffsetM)
            .Describe("Shift from the rest position, in the parent's axes")
            .Field("RotationOffset", &MoverMoveRequest::RotationOffset)
            .Describe("Turn from the rest rotation, in the mover's own axes about its origin")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MoverReachedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MoverReachedMessage>("A kinematic mover reached the end of its move")
            .Field("Mover", &MoverReachedMessage::Mover)
            .Describe("Uuid of the mover that arrived")
            .Build();
    return Descriptor;
}

void RegisterKinematicMoverTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<KinematicMoverComponent>();
    TargetWorld.RegisterComponent<KinematicMoverRuntimeComponent>();
    TargetWorld.RegisterRequest<MoverMoveRequest>();
    TargetWorld.RegisterMessage<MoverReachedMessage>();
}

namespace {

using KinematicMoverWorld = world::SystemWorld<
    world::Reads<KinematicMoverComponent, world::FixedTime>,
    world::Writes<world::TransformComponent, KinematicMoverRuntimeComponent, MoverReachedMessage>,
    world::Sends<>,
    world::Takes<MoverMoveRequest>>;

void StartMove(
    KinematicMoverRuntimeComponent& Mover,
    const world::TransformComponent& Transform,
    const MoverMoveRequest& Move
) {
    Mover.FromPosition = Transform.Position;
    Mover.FromRotation = Transform.Rotation;
    Mover.ToPosition = Mover.RestPosition.Translated(Move.OffsetM);
    Mover.ToRotation = core::SafeNormalizeQuat(Mover.RestRotation * Move.RotationOffset);
    Mover.MoveProgressFraction = 0.0f;
    Mover.Moving = true;
}

// Moves the rest pose, and a move under way, as far as the entity was moved by anyone else.
void FollowPlacing(KinematicMoverRuntimeComponent& Mover, const world::TransformComponent& Transform) {
    if (!Mover.HasRest) {
        Mover.RestPosition = Transform.Position;
        Mover.RestRotation = Transform.Rotation;
        Mover.HasRest = true;
    } else if (Transform.Position != Mover.LeftPosition || Transform.Rotation != Mover.LeftRotation) {
        const core::DVec3 MovedM = Transform.Position.OffsetFrom(Mover.LeftPosition);
        const core::Quat Turned = Transform.Rotation * glm::inverse(Mover.LeftRotation);
        for (core::WorldPosition64* Position : {&Mover.RestPosition, &Mover.FromPosition, &Mover.ToPosition}) {
            *Position = Position->Translated(MovedM);
        }
        for (core::Quat* Rotation : {&Mover.RestRotation, &Mover.FromRotation, &Mover.ToRotation}) {
            *Rotation = core::SafeNormalizeQuat(Turned * *Rotation);
        }
    }
    Mover.LeftPosition = Transform.Position;
    Mover.LeftRotation = Transform.Rotation;
}

void StepKinematicMovers(KinematicMoverWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;

    std::vector<std::pair<world::EntityId, MoverMoveRequest>> Moves;
    for (const MoverMoveRequest& Move : World.TakeRequests<MoverMoveRequest>()) {
        const world::EntityId Mover = World.Resolve(Move.Mover);
        if (World.TryGet<KinematicMoverComponent>(Mover) == nullptr) {
            PLANA_LOG_WARN("MoverMoveRequest dropped: entity {} is not a KinematicMover", Move.Mover.Id.ToString());
            continue;
        }
        Moves.emplace_back(Mover, Move);
    }

    World.Each<world::TransformComponent, KinematicMoverComponent, KinematicMoverRuntimeComponent>(
        [&](world::EntityId Entity,
            world::TransformComponent Transform,
            const KinematicMoverComponent& Authored,
            KinematicMoverRuntimeComponent& Mover) {
            FollowPlacing(Mover, Transform);
            for (const auto& [Target, Move] : Moves) {
                if (Target == Entity) {
                    StartMove(Mover, Transform, Move);
                }
            }
            if (World.IsSteeredElsewhere(Entity)) {
                Mover.Moving = false;
                return;
            }
            if (!Mover.Moving) {
                return;
            }
            const f32 StepFraction = Authored.MoveDurationSec > 0.0f ? DeltaSec / Authored.MoveDurationSec : 1.0f;
            Mover.MoveProgressFraction = std::min(1.0f, Mover.MoveProgressFraction + StepFraction);
            const f64 Alpha = static_cast<f64>(Mover.MoveProgressFraction);
            Transform.Position = core::WorldPosition64(
                Mover.FromPosition.ToDVec3() + (Mover.ToPosition.ToDVec3() - Mover.FromPosition.ToDVec3()) * Alpha
            );
            Transform.Rotation = core::SlerpShortest(Mover.FromRotation, Mover.ToRotation, Mover.MoveProgressFraction);
            World.Set(Entity, Transform);
            Mover.LeftPosition = Transform.Position;
            Mover.LeftRotation = Transform.Rotation;
            if (Mover.MoveProgressFraction >= 1.0f) {
                Mover.Moving = false;
                World.WriteMessage(MoverReachedMessage{.Mover = World.MakeRef(Entity)});
            }
        }
    );
}

}  // namespace

core::Result<void> AddKinematicMoverSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.kinematic_mover", .Stage = world::SystemStage::PrePhysics},
            &StepKinematicMovers,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
