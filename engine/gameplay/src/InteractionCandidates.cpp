#include "InteractionCandidates.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "GameplayWriteKey.h"
#include "InteractionTarget.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using InteractionCandidatesWorld = world::SystemWorld<
    world::Reads<
        InteractableComponent,
        InteractorComponent,
        PlayerComponent,
        FirstPersonCameraComponent,
        ThirdPersonCameraComponent,
        world::CameraComponent,
        world::ChildOfComponent,
        world::ActiveCamera,
        world::GlobalTransformComponent,
        physics::ColliderComponent,
        physics::SensorRuntimeComponent,
        physics::PhysicsWorld>,
    world::Writes<InteractorRuntimeComponent>>;

[[nodiscard]] world::EntityId FindEntityFollowedByCamera(
    const InteractionCandidatesWorld& World,
    world::EntityId Camera
) {
    if (const auto* FirstPerson = World.TryGet<FirstPersonCameraComponent>(Camera);
        FirstPerson != nullptr && FirstPerson->Enabled) {
        return FindFollowedEntity(World, *FirstPerson);
    }
    if (const auto* ThirdPerson = World.TryGet<ThirdPersonCameraComponent>(Camera);
        ThirdPerson != nullptr && ThirdPerson->Enabled) {
        return FindFollowedEntity(World, *ThirdPerson);
    }
    return {};
}

[[nodiscard]] bool IsDescendantOf(
    const InteractionCandidatesWorld& World,
    world::EntityId Entity,
    world::EntityId Ancestor
) {
    const auto* Link = World.TryGet<world::ChildOfComponent>(Entity);
    while (Link != nullptr) {
        const world::EntityId Parent = World.Resolve(Link->Parent);
        if (Parent == Ancestor) {
            return true;
        }
        Link = World.TryGet<world::ChildOfComponent>(Parent);
    }
    return false;
}

// The camera an interactor looks through: one whose rig follows it, else one attached under it, else the active camera
// unless that follows somebody else.
[[nodiscard]] world::EntityId FindCameraOfInteractor(
    const InteractionCandidatesWorld& World,
    world::EntityId Interactor
) {
    const world::EntityId ActiveCamera = world::ActiveCameraOf(World);
    const auto KeepBetter = [&](world::EntityId& Best, world::EntityId Camera) {
        if (!Best.IsValid() || Camera == ActiveCamera ||
            (Best != ActiveCamera && World.GetUuid(Camera) < World.GetUuid(Best))) {
            Best = Camera;
        }
    };
    world::EntityId Following{};
    world::EntityId Attached{};
    World.Each<world::CameraComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const world::CameraComponent& Camera, const world::GlobalTransformComponent&) {
            if (!Camera.IsActive) {
                return;
            }
            if (FindEntityFollowedByCamera(World, Entity) == Interactor) {
                KeepBetter(Following, Entity);
            } else if (IsDescendantOf(World, Entity, Interactor)) {
                KeepBetter(Attached, Entity);
            }
        }
    );
    if (Following.IsValid() || Attached.IsValid()) {
        return Following.IsValid() ? Following : Attached;
    }
    const auto* Camera = World.TryGet<world::CameraComponent>(ActiveCamera);
    const bool FollowsSomebody = FindEntityFollowedByCamera(World, ActiveCamera).IsValid();
    return Camera != nullptr && Camera->IsActive && !FollowsSomebody ? ActiveCamera : world::EntityId{};
}

[[nodiscard]] world::EntityId FindTargetInFront(
    const InteractionCandidatesWorld& World,
    const InteractorBody& Interactor,
    const core::WorldPosition64& Start,
    const core::Vec3& Direction,
    f64 LengthM
) {
    const physics::SweepHit Hit = World.GetResource<physics::PhysicsWorld>().SweepSphereClosest({
        .Start = Start,
        .End = Start.Translated(core::DVec3{Direction} * LengthM),
        .Radius = Interactor.Settings.ProbeRadiusM,
        .Filter = {.IgnoreSensors = true, .IgnoreEntities = std::span(&Interactor.Entity, 1u)},
    });
    if (!Hit.Hit) {
        return {};
    }
    const std::optional<InteractionTarget> Target = FindEnabledTarget(World, Hit.Entity);
    if (!Target || Target->Settings.Actions.empty()) {
        return {};
    }
    const bool InReach =
        Hit.ContactPoint.DistanceTo(Interactor.Transform.Position) <= AllowedReachM(Interactor, Target->Settings);
    return InReach ? Hit.Entity : world::EntityId{};
}

struct ProximityScore {
    bool HasVisibleAction = false;
    bool HasAvailableAction = false;
    i32 BestPriority = std::numeric_limits<i32>::min();
    f32 Closeness = 0.0f;
    core::Uuid Uuid{};
};

[[nodiscard]] bool IsBetter(const ProximityScore& First, const ProximityScore& Second) noexcept {
    if (First.HasVisibleAction != Second.HasVisibleAction) {
        return First.HasVisibleAction;
    }
    if (First.HasAvailableAction != Second.HasAvailableAction) {
        return First.HasAvailableAction;
    }
    if (First.BestPriority != Second.BestPriority) {
        return First.BestPriority > Second.BestPriority;
    }
    constexpr f32 TieTolerance = 1.0e-5f;
    if (std::abs(First.Closeness - Second.Closeness) > TieTolerance) {
        return First.Closeness > Second.Closeness;
    }
    return First.Uuid < Second.Uuid;
}

[[nodiscard]] std::vector<world::EntityId> ListCandidateEntities(
    const InteractionCandidatesWorld& World,
    const InteractorBody& Interactor
) {
    std::vector<world::EntityId> Nearby;
    const world::EntityRef& SensorRef = Interactor.Settings.ProximitySensor;
    const auto* Sensor =
        World.TryGet<physics::SensorRuntimeComponent>(SensorRef.IsSet() ? World.Resolve(SensorRef) : Interactor.Entity);
    if (Sensor != nullptr) {
        for (const world::EntityRef& Inside : Sensor->Inside) {
            Nearby.push_back(World.Resolve(Inside));
        }
    } else if (!SensorRef.IsSet()) {
        World.Each<InteractableComponent>([&](world::EntityId Entity, const InteractableComponent&) {
            Nearby.push_back(Entity);
        });
    }
    std::erase(Nearby, Interactor.Entity);
    return Nearby;
}

[[nodiscard]] f32 HorizontalAlignment(const core::Vec3& AimForward, const core::DVec3& ToTarget) {
    const core::Vec3 HorizontalAim{AimForward.x, 0.0f, AimForward.z};
    const core::DVec3 Horizontal{ToTarget.x, 0.0, ToTarget.z};
    const f64 Length = glm::length(Horizontal);
    if (Length <= 1.0e-5 || glm::length(HorizontalAim) <= 1.0e-5f) {
        return 1.0f;
    }
    return glm::dot(glm::normalize(HorizontalAim), core::Vec3{Horizontal / Length});
}

// None when the target is out of reach or every action it offers needs a line of sight that is blocked.
[[nodiscard]] std::optional<ProximityScore> ScoreTarget(
    const InteractionCandidatesWorld& World,
    const InteractorBody& Interactor,
    const core::Vec3& AimForward,
    const InteractionTarget& Target
) {
    const f64 ReachM = AllowedReachM(Interactor, Target.Settings);
    const f64 DistanceM = DistanceToTargetM(Interactor, Target);
    if (ReachM <= 0.0 || DistanceM > ReachM) {
        return std::nullopt;
    }
    const std::vector<InteractionActionItem>& Actions = Target.Settings.Actions;
    const bool NeedsSightCheck = std::ranges::any_of(Actions, &InteractionActionItem::RequiresLineOfSight);
    const bool SeesTarget =
        NeedsSightCheck && HasLineOfSight(World.GetResource<physics::PhysicsWorld>(), Interactor, Target);

    ProximityScore Score{.Uuid = World.GetUuid(Target.Entity)};
    bool ReachesAnyAction = false;
    for (const InteractionActionItem& Action : Actions) {
        if (Action.RequiresLineOfSight && !SeesTarget) {
            continue;
        }
        ReachesAnyAction = true;
        if (Action.Availability != InteractionAvailability::Hidden) {
            Score.HasVisibleAction = true;
            Score.BestPriority = std::max(Score.BestPriority, Action.Priority);
        }
        Score.HasAvailableAction =
            Score.HasAvailableAction || Action.Availability == InteractionAvailability::Available;
    }
    if (!ReachesAnyAction) {
        return std::nullopt;
    }
    const core::DVec3 ToTarget = Target.CenterPoint().OffsetFrom(Interactor.Transform.Position);
    constexpr f32 AlignmentWeight = 0.5f;
    Score.Closeness =
        1.0f - static_cast<f32>(DistanceM / ReachM) + (AlignmentWeight * HorizontalAlignment(AimForward, ToTarget));
    return Score;
}

[[nodiscard]] world::EntityId FindNearbyTarget(
    const InteractionCandidatesWorld& World,
    const InteractorBody& Interactor,
    const core::Vec3& AimForward,
    world::EntityId PreviousFocused
) {
    world::EntityId Best{};
    ProximityScore BestScore;
    for (const world::EntityId Entity : ListCandidateEntities(World, Interactor)) {
        const std::optional<InteractionTarget> Target = FindEnabledTarget(World, Entity);
        std::optional<ProximityScore> Score =
            Target ? ScoreTarget(World, Interactor, AimForward, *Target) : std::nullopt;
        if (!Score) {
            continue;
        }
        Score->Closeness += Entity == PreviousFocused ? Interactor.Settings.FocusStickinessWeight : 0.0f;
        if (!Best.IsValid() || IsBetter(*Score, BestScore)) {
            Best = Entity;
            BestScore = *Score;
        }
    }
    return Best;
}

[[nodiscard]] world::EntityId FindCandidate(
    const InteractionCandidatesWorld& World,
    const InteractorBody& Interactor,
    world::EntityId PreviousFocused
) {
    const core::Vec3 BodyForward = Interactor.Transform.GetForward();
    const f64 ReachM = static_cast<f64>(Interactor.Settings.ReachM);
    const InteractionProbeMode Mode = Interactor.Settings.ProbeMode;
    switch (Mode) {
        case InteractionProbeMode::Manual:
            return {};
        case InteractionProbeMode::BodyForward: {
            const core::WorldPosition64 Start = Interactor.Transform.TransformPoint(Interactor.Settings.ProbeOffsetM);
            return FindTargetInFront(World, Interactor, Start, BodyForward, ReachM);
        }
        case InteractionProbeMode::Proximity:
            return FindNearbyTarget(World, Interactor, BodyForward, PreviousFocused);
        case InteractionProbeMode::Camera:
        case InteractionProbeMode::CameraOrProximity: {
            const auto* Camera =
                World.TryGet<world::GlobalTransformComponent>(FindCameraOfInteractor(World, Interactor.Entity));
            world::EntityId LookedAt{};
            if (Camera != nullptr) {
                const f64 LookLengthM = Camera->Position.DistanceTo(Interactor.Transform.Position) + ReachM;
                LookedAt = FindTargetInFront(World, Interactor, Camera->Position, Camera->GetForward(), LookLengthM);
            }
            if (LookedAt.IsValid() || Mode == InteractionProbeMode::Camera) {
                return LookedAt;
            }
            const core::Vec3 AimForward = Camera != nullptr ? Camera->GetForward() : BodyForward;
            return FindNearbyTarget(World, Interactor, AimForward, PreviousFocused);
        }
    }
    return {};
}

void StepInteractionCandidates(InteractionCandidatesWorld& World) {
    World.Each<InteractorComponent, InteractorRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const InteractorComponent& Settings,
            InteractorRuntimeComponent& Focus,
            const world::GlobalTransformComponent& Transform) {
            if (World.IsSteeredElsewhere(Entity)) {
                return;
            }
            if (Focus.InProgress) {
                Focus.Candidate = Focus.Focused;
                return;
            }
            const InteractorBody Interactor{.Entity = Entity, .Settings = Settings, .Transform = Transform};
            const world::EntityId Target = FindCandidate(World, Interactor, World.Resolve(Focus.Focused));
            Focus.Candidate = Target.IsValid() ? World.MakeRef(Target) : world::EntityRef{};
        }
    );
}

}  // namespace

world::SystemDescription DescribeInteractionCandidatesSystem() {
    return world::MakeSystem(
        {.Name = "gameplay.interaction_candidates",
         .Stage = world::SystemStage::Gameplay,
         .InPause = world::WhilePaused::RunsInAnyPause},
        &StepInteractionCandidates,
        GameplayWrite
    );
}

}  // namespace plana::gameplay
