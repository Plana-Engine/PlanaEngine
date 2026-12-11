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
            "KinematicMover",
            "Moves the entity between poses when the game sends a MoverMoveRequest (doors, lifts, platforms)"
        )
            .Field(
                "MoveDurationSec",
                &KinematicMoverComponent::MoveDurationSec,
                core::FieldFlags::Default,
                "How long one move takes, whatever its length"
            )
            .AtLeast(0.0f)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& KinematicMoverRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KinematicMoverRuntimeComponent>(
            "KinematicMoverRuntime",
            "Where a kinematic mover rests and the move under way (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("RestPosition", &KinematicMoverRuntimeComponent::RestPosition, Telemetry)
            .Field("RestRotation", &KinematicMoverRuntimeComponent::RestRotation, Telemetry)
            .Field("FromPosition", &KinematicMoverRuntimeComponent::FromPosition, Telemetry)
            .Field("FromRotation", &KinematicMoverRuntimeComponent::FromRotation, Telemetry)
            .Field("ToPosition", &KinematicMoverRuntimeComponent::ToPosition, Telemetry)
            .Field("ToRotation", &KinematicMoverRuntimeComponent::ToRotation, Telemetry)
            .Field("MoveProgressFraction", &KinematicMoverRuntimeComponent::MoveProgressFraction, Telemetry)
            .Field("Moving", &KinematicMoverRuntimeComponent::Moving, Telemetry)
            .Field("HasRest", &KinematicMoverRuntimeComponent::HasRest, Telemetry)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MoverMoveRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MoverMoveRequest>(
            "MoverMoveRequest",
            "Moves a kinematic mover to an offset from its rest pose"
        )
            .Field("Mover", &MoverMoveRequest::Mover, core::FieldFlags::Default, "Uuid of the KinematicMover entity")
            .Field(
                "OffsetM",
                &MoverMoveRequest::OffsetM,
                core::FieldFlags::Default,
                "Shift from the rest position, in the parent's axes"
            )
            .Field(
                "RotationOffset",
                &MoverMoveRequest::RotationOffset,
                core::FieldFlags::Default,
                "Turn from the rest rotation, in the mover's own axes about its origin"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MoverReachedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MoverReachedMessage>("MoverReachedMessage", "A kinematic mover reached the end of its move")
            .Field("Mover", &MoverReachedMessage::Mover, core::FieldFlags::Default, "Uuid of the mover that arrived")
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

void StepKinematicMovers(KinematicMoverWorld& World) {
    World.MatchRuntimeComponents<KinematicMoverRuntimeComponent>();
    const f32 DeltaSec = static_cast<f32>(World.GetResource<world::FixedTime>().DeltaSec);

    std::vector<std::pair<world::EntityId, MoverMoveRequest>> Moves;
    for (const MoverMoveRequest& Move : World.TakeRequests<MoverMoveRequest>()) {
        const world::EntityId Mover = World.Resolve(Move.Mover);
        if (World.TryGet<KinematicMoverComponent>(Mover) == nullptr) {
            PLANA_LOG_WARN(
                Gameplay,
                "MoverMoveRequest dropped: entity {} is not a KinematicMover",
                Move.Mover.Id.ToString()
            );
            continue;
        }
        Moves.emplace_back(Mover, Move);
    }

    World.Each<world::TransformComponent, KinematicMoverComponent, KinematicMoverRuntimeComponent>(
        [&](world::EntityId Entity,
            world::TransformComponent& Transform,
            const KinematicMoverComponent& Authored,
            KinematicMoverRuntimeComponent& Mover) {
            if (!Mover.HasRest) {
                Mover.RestPosition = Transform.Position;
                Mover.RestRotation = Transform.Rotation;
                Mover.HasRest = true;
            }
            // The last request of a tick for a mover wins.
            for (const auto& [Target, Move] : Moves) {
                if (Target == Entity) {
                    StartMove(Mover, Transform, Move);
                }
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
