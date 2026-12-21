#include "plana/gameplay/Interaction.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "GameplayWriteKey.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

constexpr f32 ProgressCompletionEpsilonSec = 1.0e-5f;
constexpr f64 RayTargetClearanceM = 1.0e-3;
constexpr u32 MaxParentChainDepth = 16;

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
    world::Writes<InteractableRuntimeComponent, InteractorRuntimeComponent>>;

using InteractionWorld = world::SystemWorld<
    world::Reads<
        InteractableComponent,
        InteractorComponent,
        InteractorAffordancesComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        world::GlobalTransformComponent,
        physics::ColliderComponent,
        physics::PhysicsWorld>,
    world::Writes<
        InteractableRuntimeComponent,
        InteractorRuntimeComponent,
        InteractionMessage,
        InteractionCanceledMessage>,
    world::Sends<>,
    world::
        Takes<InteractRequest, InteractionCancelRequest, InteractionClaimSlotRequest, InteractionReleaseSlotRequest>>;

[[nodiscard]] core::Vec3 ClampLocalColliderPoint(
    const physics::ColliderComponent& Collider,
    const core::Vec3& LocalPoint,
    const core::Vec3& AbsoluteScale
) noexcept {
    switch (Collider.Shape) {
        case physics::ColliderShapeKind::Box:
        case physics::ColliderShapeKind::ConvexHull:
        case physics::ColliderShapeKind::StaticTriangleMesh: {
            const core::Vec3 ScaledHalf = Collider.HalfExtentsM * AbsoluteScale;
            return glm::clamp(LocalPoint, -ScaledHalf, ScaledHalf);
        }
        case physics::ColliderShapeKind::Sphere: {
            const f32 MaxScale = std::max({AbsoluteScale.x, AbsoluteScale.y, AbsoluteScale.z});
            const f32 RadiusM = Collider.RadiusM * MaxScale;
            const f32 DistanceM = glm::length(LocalPoint);
            if (DistanceM <= RadiusM || DistanceM <= 1.0e-6f) {
                return LocalPoint;
            }
            return LocalPoint * (RadiusM / DistanceM);
        }
        case physics::ColliderShapeKind::Capsule: {
            const f32 HalfHeightM = Collider.HalfHeightM * AbsoluteScale.y;
            const f32 RadialScale = std::max(AbsoluteScale.x, AbsoluteScale.z);
            const f32 RadiusM = Collider.RadiusM * RadialScale;
            const core::Vec3 SpinePoint{0.0f, std::clamp(LocalPoint.y, -HalfHeightM, HalfHeightM), 0.0f};
            const core::Vec3 FromSpine = LocalPoint - SpinePoint;
            const f32 DistanceM = glm::length(FromSpine);
            if (DistanceM <= RadiusM || DistanceM <= 1.0e-6f) {
                return LocalPoint;
            }
            return SpinePoint + FromSpine * (RadiusM / DistanceM);
        }
        case physics::ColliderShapeKind::Cylinder: {
            const f32 HalfHeightM = Collider.HalfHeightM * AbsoluteScale.y;
            const f32 RadialScale = std::max(AbsoluteScale.x, AbsoluteScale.z);
            const f32 RadiusM = Collider.RadiusM * RadialScale;
            core::Vec2 Horizontal{LocalPoint.x, LocalPoint.z};
            const f32 HorizontalLength = glm::length(Horizontal);
            if (HorizontalLength > RadiusM && HorizontalLength > 1.0e-6f) {
                Horizontal *= (RadiusM / HorizontalLength);
            }
            return core::Vec3{Horizontal.x, std::clamp(LocalPoint.y, -HalfHeightM, HalfHeightM), Horizontal.y};
        }
    }
    return core::Vec3{0.0f, 0.0f, 0.0f};
}

[[nodiscard]] core::WorldPosition64 TargetCenterPoint(
    const world::GlobalTransformComponent& TargetTransform,
    const physics::ColliderComponent* Collider
) noexcept {
    if (Collider == nullptr || !Collider->Enabled) {
        return TargetTransform.Position;
    }
    return TargetTransform.TransformPoint(Collider->LocalOffsetM);
}

[[nodiscard]] core::WorldPosition64 ClosestTargetPoint(
    const world::GlobalTransformComponent& TargetTransform,
    const physics::ColliderComponent* Collider,
    const core::WorldPosition64& FromPosition
) noexcept {
    if (Collider == nullptr || !Collider->Enabled) {
        return TargetTransform.Position;
    }
    const core::WorldPosition64 Center = TargetTransform.TransformPoint(Collider->LocalOffsetM);
    const core::Quat ShapeRotation = glm::normalize(TargetTransform.Rotation * Collider->LocalRotation);
    const core::Vec3 WorldDelta{FromPosition.OffsetFrom(Center)};
    const core::Vec3 LocalPoint = glm::inverse(ShapeRotation) * WorldDelta;
    const core::Vec3 ClampedLocal = ClampLocalColliderPoint(*Collider, LocalPoint, glm::abs(TargetTransform.Scale));
    return Center.Translated(core::DVec3{ShapeRotation * ClampedLocal});
}

[[nodiscard]] bool RayReachesPoint(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& ProbeOrigin,
    const core::WorldPosition64& TargetPoint,
    world::EntityId InteractorEntity,
    world::EntityId TargetEntity
) {
    const core::DVec3 Delta = TargetPoint.OffsetFrom(ProbeOrigin);
    const f64 LengthM = glm::length(Delta);
    if (LengthM <= RayTargetClearanceM) {
        return true;
    }
    const core::Vec3 Direction{Delta / LengthM};
    const std::array<world::EntityId, 2> IgnoredEntities{InteractorEntity, TargetEntity};
    const physics::RaycastHit Hit = Physics.RaycastClosest(
        physics::RaycastQuery{
            .Origin = ProbeOrigin,
            .Direction = Direction,
            .MaxDistance = LengthM - RayTargetClearanceM,
            .Filter = {.IgnoreSensors = true, .IgnoreEntities = IgnoredEntities},
        }
    );
    return !Hit.Hit;
}

template <typename ViewType>
[[nodiscard]] bool HasLineOfSightToTarget(
    const ViewType& World,
    world::EntityId InteractorEntity,
    const world::GlobalTransformComponent& InteractorTransform,
    const InteractorComponent& Interactor,
    world::EntityId TargetEntity,
    const world::GlobalTransformComponent& TargetTransform
) {
    const physics::PhysicsWorld& Physics = World.template GetResource<physics::PhysicsWorld>();
    const core::WorldPosition64 ProbeOrigin = InteractorTransform.TransformPoint(Interactor.ProbeOffsetM);
    const auto* Collider = World.template TryGet<physics::ColliderComponent>(TargetEntity);
    const core::WorldPosition64 ClosestPoint = ClosestTargetPoint(TargetTransform, Collider, ProbeOrigin);
    if (RayReachesPoint(Physics, ProbeOrigin, ClosestPoint, InteractorEntity, TargetEntity)) {
        return true;
    }
    const core::WorldPosition64 CenterPoint = TargetCenterPoint(TargetTransform, Collider);
    return RayReachesPoint(Physics, ProbeOrigin, CenterPoint, InteractorEntity, TargetEntity);
}

[[nodiscard]] bool IsActionConsumed(const InteractableRuntimeComponent* Runtime, core::StringId Action) noexcept {
    return Runtime != nullptr && std::ranges::contains(Runtime->ConsumedActions, Action);
}

[[nodiscard]] bool HasUnconsumedAction(
    const InteractableComponent& Interactable,
    const InteractableRuntimeComponent* Runtime
) noexcept {
    return std::ranges::any_of(Interactable.Actions, [&](const InteractionActionItem& Entry) {
        return !Entry.SingleUse || !IsActionConsumed(Runtime, Entry.Action);
    });
}

[[nodiscard]] bool CameraClaimedByOther(
    const InteractionCandidatesWorld& World,
    world::EntityId CameraEntity,
    world::EntityId InteractorEntity
) {
    if (const auto* FirstPerson = World.TryGet<FirstPersonCameraComponent>(CameraEntity);
        FirstPerson != nullptr && FirstPerson->Enabled) {
        const world::EntityId Followed = FindFollowedEntity(World, *FirstPerson);
        if (Followed.IsValid() && Followed != InteractorEntity) {
            return true;
        }
    }
    if (const auto* ThirdPerson = World.TryGet<ThirdPersonCameraComponent>(CameraEntity);
        ThirdPerson != nullptr && ThirdPerson->Enabled) {
        const world::EntityId Followed = FindFollowedEntity(World, *ThirdPerson);
        if (Followed.IsValid() && Followed != InteractorEntity) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsDescendantOf(
    const InteractionCandidatesWorld& World,
    world::EntityId Entity,
    world::EntityId Ancestor
) {
    world::EntityId Current = Entity;
    for (u32 Depth = 0; Depth < MaxParentChainDepth && Current.IsValid(); ++Depth) {
        const auto* Parent = World.TryGet<world::ChildOfComponent>(Current);
        if (Parent == nullptr) {
            return false;
        }
        const world::EntityId ResolvedParent = World.Resolve(Parent->Parent);
        if (ResolvedParent == Ancestor) {
            return true;
        }
        Current = ResolvedParent;
    }
    return false;
}

[[nodiscard]] world::EntityId FindCameraForInteractor(
    const InteractionCandidatesWorld& World,
    world::EntityId InteractorEntity
) {
    const world::EntityId ActiveCameraEntity = world::ActiveCameraOf(World);
    world::EntityId MatchedRigCamera{};
    world::EntityId MatchedChildCamera{};

    World.Each<world::CameraComponent, world::GlobalTransformComponent>(
        [&](world::EntityId CameraEntity,
            const world::CameraComponent& Camera,
            const world::GlobalTransformComponent& /*Transform*/) {
            if (!Camera.IsActive) {
                return;
            }
            bool FollowsThisInteractor = false;
            if (const auto* FirstPerson = World.TryGet<FirstPersonCameraComponent>(CameraEntity);
                FirstPerson != nullptr && FirstPerson->Enabled &&
                FindFollowedEntity(World, *FirstPerson) == InteractorEntity) {
                FollowsThisInteractor = true;
            }
            if (const auto* ThirdPerson = World.TryGet<ThirdPersonCameraComponent>(CameraEntity);
                ThirdPerson != nullptr && ThirdPerson->Enabled &&
                FindFollowedEntity(World, *ThirdPerson) == InteractorEntity) {
                FollowsThisInteractor = true;
            }
            if (FollowsThisInteractor) {
                if (!MatchedRigCamera.IsValid() || CameraEntity == ActiveCameraEntity ||
                    World.GetUuid(CameraEntity) < World.GetUuid(MatchedRigCamera)) {
                    MatchedRigCamera = CameraEntity;
                }
                return;
            }
            if (IsDescendantOf(World, CameraEntity, InteractorEntity)) {
                if (!MatchedChildCamera.IsValid() || CameraEntity == ActiveCameraEntity ||
                    World.GetUuid(CameraEntity) < World.GetUuid(MatchedChildCamera)) {
                    MatchedChildCamera = CameraEntity;
                }
            }
        }
    );

    if (MatchedRigCamera.IsValid()) {
        return MatchedRigCamera;
    }
    if (MatchedChildCamera.IsValid()) {
        return MatchedChildCamera;
    }
    const auto* ActiveCamera =
        ActiveCameraEntity.IsValid() ? World.TryGet<world::CameraComponent>(ActiveCameraEntity) : nullptr;
    if (ActiveCamera != nullptr && ActiveCamera->IsActive &&
        !CameraClaimedByOther(World, ActiveCameraEntity, InteractorEntity)) {
        return ActiveCameraEntity;
    }
    return {};
}

[[nodiscard]] world::EntityId SweepForCandidate(
    const InteractionCandidatesWorld& World,
    const core::WorldPosition64& SweepStart,
    const core::Vec3& SweepDirection,
    f64 SweepLengthM,
    world::EntityId InteractorEntity,
    const core::WorldPosition64& InteractorPosition,
    const InteractorComponent& Interactor
) {
    const physics::SweepHit Hit = World.GetResource<physics::PhysicsWorld>().SweepSphereClosest(
        physics::SphereSweepQuery{
            .Start = SweepStart,
            .End = SweepStart.Translated(core::DVec3{SweepDirection} * SweepLengthM),
            .Radius = Interactor.ProbeRadiusM,
            .Filter =
                {.IgnoreSensors = true, .IgnoreEntities = std::span<const world::EntityId>(&InteractorEntity, 1u)},
        }
    );
    if (!Hit.Hit) {
        return {};
    }
    const auto* Interactable = World.TryGet<InteractableComponent>(Hit.Entity);
    const auto* InteractableRuntime = World.TryGet<InteractableRuntimeComponent>(Hit.Entity);
    if (Interactable == nullptr || !Interactable->Enabled || !HasUnconsumedAction(*Interactable, InteractableRuntime)) {
        return {};
    }
    const f64 AllowedReachM = static_cast<f64>(std::min(Interactor.ReachM, Interactable->MaxDistanceM));
    return Hit.ContactPoint.DistanceTo(InteractorPosition) <= AllowedReachM ? Hit.Entity : world::EntityId{};
}

struct ProximityCandidateScore {
    world::EntityId Entity{};
    core::Uuid Uuid{};
    bool HasVisibleAction = false;
    bool HasAvailableAction = false;
    i32 BestPriority = std::numeric_limits<i32>::min();
    f32 UtilityScore = -std::numeric_limits<f32>::infinity();
};

[[nodiscard]] bool IsBetterProximityCandidate(
    const ProximityCandidateScore& First,
    const ProximityCandidateScore& Second
) noexcept {
    if (First.HasVisibleAction != Second.HasVisibleAction) {
        return First.HasVisibleAction;
    }
    if (First.HasAvailableAction != Second.HasAvailableAction) {
        return First.HasAvailableAction;
    }
    if (First.BestPriority != Second.BestPriority) {
        return First.BestPriority > Second.BestPriority;
    }
    constexpr f32 ScoreTieTolerance = 1.0e-5f;
    if (std::abs(First.UtilityScore - Second.UtilityScore) > ScoreTieTolerance) {
        return First.UtilityScore > Second.UtilityScore;
    }
    return First.Uuid < Second.Uuid;
}

[[nodiscard]] world::EntityId FindProximityCandidate(
    const InteractionCandidatesWorld& World,
    world::EntityId InteractorEntity,
    const world::GlobalTransformComponent& InteractorTransform,
    const InteractorComponent& Interactor,
    const core::Vec3& AimForward,
    world::EntityId PreviousFocused
) {
    const bool UsesSensor =
        Interactor.ProximitySensor.IsSet() || World.Has<physics::SensorRuntimeComponent>(InteractorEntity);
    std::vector<world::EntityId> Candidates;
    if (UsesSensor) {
        const world::EntityId SensorEntity =
            Interactor.ProximitySensor.IsSet() ? World.Resolve(Interactor.ProximitySensor) : InteractorEntity;
        const auto* Sensor =
            SensorEntity.IsValid() ? World.TryGet<physics::SensorRuntimeComponent>(SensorEntity) : nullptr;
        if (Sensor == nullptr || Sensor->Inside.empty()) {
            return {};
        }
        Candidates.reserve(Sensor->Inside.size());
        for (const world::EntityRef& InsideRef : Sensor->Inside) {
            const world::EntityId Resolved = World.Resolve(InsideRef);
            if (Resolved.IsValid()) {
                Candidates.push_back(Resolved);
            }
        }
    } else {
        World.Each<InteractableComponent, world::GlobalTransformComponent>(
            [&](world::EntityId TargetEntity,
                const InteractableComponent& Interactable,
                const world::GlobalTransformComponent& /*TargetTransform*/) {
                if (Interactable.Enabled && TargetEntity != InteractorEntity) {
                    Candidates.push_back(TargetEntity);
                }
            }
        );
    }

    std::optional<ProximityCandidateScore> Best;
    for (const world::EntityId TargetEntity : Candidates) {
        if (!TargetEntity.IsValid() || TargetEntity == InteractorEntity) {
            continue;
        }
        const auto* Interactable = World.TryGet<InteractableComponent>(TargetEntity);
        const auto* InteractableRuntime = World.TryGet<InteractableRuntimeComponent>(TargetEntity);
        const auto* TargetTransform = World.TryGet<world::GlobalTransformComponent>(TargetEntity);
        if (Interactable == nullptr || !Interactable->Enabled || TargetTransform == nullptr ||
            !HasUnconsumedAction(*Interactable, InteractableRuntime)) {
            continue;
        }
        const f64 AllowedReachM = static_cast<f64>(std::min(Interactor.ReachM, Interactable->MaxDistanceM));
        if (AllowedReachM <= 0.0) {
            continue;
        }
        const auto* Collider = World.TryGet<physics::ColliderComponent>(TargetEntity);
        const core::WorldPosition64 ClosestPoint =
            ClosestTargetPoint(*TargetTransform, Collider, InteractorTransform.Position);
        const f64 DistanceM = ClosestPoint.DistanceTo(InteractorTransform.Position);
        if (DistanceM > AllowedReachM) {
            continue;
        }

        std::optional<bool> LineOfSightCached;
        const auto CheckLineOfSight = [&]() {
            if (!LineOfSightCached.has_value()) {
                LineOfSightCached = HasLineOfSightToTarget(
                    World,
                    InteractorEntity,
                    InteractorTransform,
                    Interactor,
                    TargetEntity,
                    *TargetTransform
                );
            }
            return *LineOfSightCached;
        };

        bool AnyReachableAction = false;
        bool HasVisibleAction = false;
        bool HasAvailableAction = false;
        i32 BestPriority = std::numeric_limits<i32>::min();
        for (const InteractionActionItem& Entry : Interactable->Actions) {
            if (Entry.SingleUse && IsActionConsumed(InteractableRuntime, Entry.Action)) {
                continue;
            }
            if (Entry.RequiresLineOfSight && !CheckLineOfSight()) {
                continue;
            }
            AnyReachableAction = true;
            if (Entry.Availability != InteractionAvailability::Hidden) {
                HasVisibleAction = true;
                BestPriority = std::max(BestPriority, Entry.Priority);
                if (Entry.Availability == InteractionAvailability::Available) {
                    HasAvailableAction = true;
                }
            }
        }
        if (!AnyReachableAction) {
            continue;
        }

        const core::WorldPosition64 CenterPoint = TargetCenterPoint(*TargetTransform, Collider);
        const core::DVec3 ToTarget = CenterPoint.OffsetFrom(InteractorTransform.Position);
        const core::DVec3 HorizontalToTarget{ToTarget.x, 0.0, ToTarget.z};
        const f64 HorizontalLength = glm::length(HorizontalToTarget);
        const f32 AlignmentScore = HorizontalLength > 1.0e-5
            ? glm::dot(
                  glm::normalize(core::Vec3{AimForward.x, 0.0f, AimForward.z}),
                  core::Vec3{HorizontalToTarget / HorizontalLength}
              )
            : 1.0f;
        const f32 DistanceScore = 1.0f - static_cast<f32>(DistanceM / AllowedReachM);
        const f32 StickinessScore = TargetEntity == PreviousFocused ? Interactor.FocusStickinessWeight : 0.0f;
        const ProximityCandidateScore CandidateScore{
            .Entity = TargetEntity,
            .Uuid = World.GetUuid(TargetEntity),
            .HasVisibleAction = HasVisibleAction,
            .HasAvailableAction = HasAvailableAction,
            .BestPriority = BestPriority,
            .UtilityScore = DistanceScore + 0.5f * AlignmentScore + StickinessScore,
        };
        if (!Best.has_value() || IsBetterProximityCandidate(CandidateScore, *Best)) {
            Best = CandidateScore;
        }
    }
    return Best.has_value() ? Best->Entity : world::EntityId{};
}

[[nodiscard]] world::EntityId FindCandidateForInteractor(
    const InteractionCandidatesWorld& World,
    world::EntityId InteractorEntity,
    const world::GlobalTransformComponent& InteractorTransform,
    const InteractorComponent& Interactor,
    world::EntityId PreviousFocused
) {
    switch (Interactor.ProbeMode) {
        case InteractionProbeMode::Manual:
            return {};
        case InteractionProbeMode::BodyForward: {
            const core::WorldPosition64 Start = InteractorTransform.TransformPoint(Interactor.ProbeOffsetM);
            return SweepForCandidate(
                World,
                Start,
                InteractorTransform.GetForward(),
                static_cast<f64>(Interactor.ReachM),
                InteractorEntity,
                InteractorTransform.Position,
                Interactor
            );
        }
        case InteractionProbeMode::Proximity:
            return FindProximityCandidate(
                World,
                InteractorEntity,
                InteractorTransform,
                Interactor,
                InteractorTransform.GetForward(),
                PreviousFocused
            );
        case InteractionProbeMode::Camera:
        case InteractionProbeMode::CameraOrProximity: {
            const world::EntityId CameraEntity = FindCameraForInteractor(World, InteractorEntity);
            const auto* CameraTransform =
                CameraEntity.IsValid() ? World.TryGet<world::GlobalTransformComponent>(CameraEntity) : nullptr;
            if (CameraTransform != nullptr) {
                const f64 LookLengthM = CameraTransform->Position.DistanceTo(InteractorTransform.Position) +
                    static_cast<f64>(Interactor.ReachM);
                const world::EntityId LookedAt = SweepForCandidate(
                    World,
                    CameraTransform->Position,
                    CameraTransform->GetForward(),
                    LookLengthM,
                    InteractorEntity,
                    InteractorTransform.Position,
                    Interactor
                );
                if (LookedAt.IsValid() || Interactor.ProbeMode == InteractionProbeMode::Camera) {
                    return LookedAt;
                }
            } else if (Interactor.ProbeMode == InteractionProbeMode::Camera) {
                return {};
            }
            const core::Vec3 AimForward =
                CameraTransform != nullptr ? CameraTransform->GetForward() : InteractorTransform.GetForward();
            return FindProximityCandidate(
                World,
                InteractorEntity,
                InteractorTransform,
                Interactor,
                AimForward,
                PreviousFocused
            );
        }
    }
    return {};
}

void StepInteractionCandidates(InteractionCandidatesWorld& World) {
    World.Each<InteractableRuntimeComponent>([&](world::EntityId /*Entity*/, InteractableRuntimeComponent& Runtime) {
        Runtime.ConsumedActions.clear();
    });
    World.Each<InteractorComponent, InteractorRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const InteractorComponent& Interactor,
            InteractorRuntimeComponent& Runtime,
            const world::GlobalTransformComponent& Transform) {
            if (Runtime.InProgress) {
                Runtime.Candidate = Runtime.Focused;
                return;
            }
            const world::EntityId PreviousFocused = World.Resolve(Runtime.Focused);
            const world::EntityId Target =
                FindCandidateForInteractor(World, Entity, Transform, Interactor, PreviousFocused);
            Runtime.Candidate = Target.IsValid() ? World.MakeRef(Target) : world::EntityRef{};
        }
    );
}

struct EvaluatedActionEntry {
    InteractionOptionItem Option{};
    bool SingleUse = false;
    bool RequiresLineOfSight = true;
    usize DeclarationOrder = 0;
};

void SyncInteractableSlots(
    const InteractionWorld& World,
    const InteractableComponent& Interactable,
    InteractableRuntimeComponent& Runtime
) {
    std::vector<InteractionSlotStateItem> Updated;
    Updated.reserve(Interactable.Slots.size());
    for (const InteractionSlotItem& Definition : Interactable.Slots) {
        InteractionSlotStateItem Entry{.Slot = Definition.Slot};
        if (Interactable.Enabled) {
            if (const InteractionSlotStateItem* Existing = FindInteractionSlotState(Runtime, Definition.Slot);
                Existing != nullptr && Existing->Phase != InteractionSlotPhase::Free &&
                World.Resolve(Existing->User).IsValid()) {
                Entry.Phase = Existing->Phase;
                Entry.User = Existing->User;
            }
        }
        Updated.push_back(Entry);
    }
    Runtime.Slots = std::move(Updated);
}

[[nodiscard]] InteractionSlotStateItem* FindMutableSlotState(
    InteractableRuntimeComponent& Runtime,
    core::StringId Slot
) noexcept {
    for (InteractionSlotStateItem& Entry : Runtime.Slots) {
        if (Entry.Slot == Slot) {
            return &Entry;
        }
    }
    return nullptr;
}

void ReleaseSlotOwnedBy(
    const InteractionWorld& World,
    InteractableRuntimeComponent& Runtime,
    world::EntityId InteractorEntity,
    core::StringId Slot
) {
    for (InteractionSlotStateItem& Entry : Runtime.Slots) {
        if ((Slot.IsEmpty() || Entry.Slot == Slot) && World.Resolve(Entry.User) == InteractorEntity) {
            Entry.Phase = InteractionSlotPhase::Free;
            Entry.User = {};
        }
    }
}

void ApplySlotRequests(InteractionWorld& World) {
    for (const InteractionReleaseSlotRequest& Request : World.TakeRequests<InteractionReleaseSlotRequest>()) {
        const world::EntityId InteractorEntity = World.Resolve(Request.Interactor);
        const world::EntityId TargetEntity = World.Resolve(Request.Target);
        auto* Runtime = TargetEntity.IsValid() ? World.TryGet<InteractableRuntimeComponent>(TargetEntity) : nullptr;
        if (!InteractorEntity.IsValid() || Runtime == nullptr) {
            continue;
        }
        ReleaseSlotOwnedBy(World, *Runtime, InteractorEntity, Request.Slot);
    }

    for (const InteractionClaimSlotRequest& Request : World.TakeRequests<InteractionClaimSlotRequest>()) {
        const world::EntityId InteractorEntity = World.Resolve(Request.Interactor);
        const world::EntityId TargetEntity = World.Resolve(Request.Target);
        const auto* Interactable = TargetEntity.IsValid() ? World.TryGet<InteractableComponent>(TargetEntity) : nullptr;
        auto* Runtime = TargetEntity.IsValid() ? World.TryGet<InteractableRuntimeComponent>(TargetEntity) : nullptr;
        if (!InteractorEntity.IsValid() || !World.Has<InteractorComponent>(InteractorEntity) ||
            Interactable == nullptr || !Interactable->Enabled || Runtime == nullptr) {
            continue;
        }
        if (!Request.Slot.IsEmpty()) {
            InteractionSlotStateItem* TargetSlot = FindMutableSlotState(*Runtime, Request.Slot);
            if (TargetSlot != nullptr &&
                (TargetSlot->Phase == InteractionSlotPhase::Free ||
                 World.Resolve(TargetSlot->User) == InteractorEntity)) {
                ReleaseSlotOwnedBy(World, *Runtime, InteractorEntity, {});
                TargetSlot->Phase = InteractionSlotPhase::Claimed;
                TargetSlot->User = World.MakeRef(InteractorEntity);
            }
            continue;
        }
        const bool AlreadyHoldsOne = std::ranges::any_of(Runtime->Slots, [&](const InteractionSlotStateItem& Entry) {
            return Entry.Phase != InteractionSlotPhase::Free && World.Resolve(Entry.User) == InteractorEntity;
        });
        if (AlreadyHoldsOne) {
            continue;
        }
        for (InteractionSlotStateItem& Entry : Runtime->Slots) {
            if (Entry.Phase == InteractionSlotPhase::Free) {
                Entry.Phase = InteractionSlotPhase::Claimed;
                Entry.User = World.MakeRef(InteractorEntity);
                break;
            }
        }
    }
}

void ResetProgressFields(InteractorRuntimeComponent& Runtime) {
    Runtime.InProgress = false;
    Runtime.ElapsedSec = 0.0f;
    Runtime.DurationSec = 0.0f;
    Runtime.ProgressFraction = 0.0f;
    Runtime.ActivePlayer = {};
    Runtime.ActiveInputAction = {};
    Runtime.ActiveToggleMode = false;
}

void CancelActiveProgress(
    InteractionWorld& World,
    world::EntityId InteractorEntity,
    InteractorRuntimeComponent& Runtime,
    InteractionCancelReason Reason
) {
    const world::EntityId TargetEntity = World.Resolve(Runtime.Focused);
    if (!Runtime.SelectedSlot.IsEmpty() && TargetEntity.IsValid()) {
        if (auto* TargetRuntime = World.TryGet<InteractableRuntimeComponent>(TargetEntity)) {
            if (InteractionSlotStateItem* SlotState = FindMutableSlotState(*TargetRuntime, Runtime.SelectedSlot);
                SlotState != nullptr && SlotState->Phase == InteractionSlotPhase::Claimed &&
                World.Resolve(SlotState->User) == InteractorEntity) {
                SlotState->Phase = InteractionSlotPhase::Free;
                SlotState->User = {};
            }
        }
    }
    World.WriteMessage(
        InteractionCanceledMessage{
            .Player = Runtime.ActivePlayer,
            .Interactor = World.MakeRef(InteractorEntity),
            .Target = Runtime.Focused,
            .Action = Runtime.SelectedAction,
            .Slot = Runtime.SelectedSlot,
            .Reason = Reason,
        }
    );
    ResetProgressFields(Runtime);
}

[[nodiscard]] const InteractionOverrideItem* FindMatchingOverride(
    const InteractorAffordancesComponent* Affordances,
    const InteractionWorld& World,
    world::EntityId TargetEntity,
    core::StringId Action,
    core::StringId Slot
) {
    if (Affordances == nullptr || World.Resolve(Affordances->Target) != TargetEntity) {
        return nullptr;
    }
    const InteractionOverrideItem* WildcardMatch = nullptr;
    for (const InteractionOverrideItem& Entry : Affordances->Overrides) {
        if (Entry.Action != Action) {
            continue;
        }
        if (Entry.Slot == Slot) {
            return &Entry;
        }
        if (Entry.Slot.IsEmpty()) {
            WildcardMatch = &Entry;
        }
    }
    return WildcardMatch;
}

[[nodiscard]] std::optional<EvaluatedActionEntry> EvaluateSingleAction(
    const InteractionWorld& World,
    world::EntityId InteractorEntity,
    const InteractorComponent& Interactor,
    const InteractorAffordancesComponent* Affordances,
    world::EntityId TargetEntity,
    const InteractableComponent& Interactable,
    const InteractableRuntimeComponent& TargetRuntime,
    const InteractionActionItem& Authored,
    usize DeclarationOrder
) {
    if (Authored.Action.IsEmpty()) {
        return std::nullopt;
    }
    if (Authored.SingleUse && IsActionConsumed(&TargetRuntime, Authored.Action)) {
        return std::nullopt;
    }

    InteractionAvailability Availability = Authored.Availability;
    std::string Prompt = Authored.Prompt;
    std::string DisabledReason = Authored.DisabledReason;

    if (const InteractionOverrideItem* Override =
            FindMatchingOverride(Affordances, World, TargetEntity, Authored.Action, Authored.Slot)) {
        Availability = Override->Availability;
        if (!Override->Prompt.empty()) {
            Prompt = Override->Prompt;
        }
        if (!Override->DisabledReason.empty()) {
            DisabledReason = Override->DisabledReason;
        }
    }
    if (Availability == InteractionAvailability::Hidden) {
        return std::nullopt;
    }

    if (!Authored.Slot.IsEmpty()) {
        const InteractionSlotItem* SlotDefinition = FindInteractionSlot(Interactable, Authored.Slot);
        const InteractionSlotStateItem* SlotState = FindInteractionSlotState(TargetRuntime, Authored.Slot);
        if (SlotDefinition == nullptr || SlotState == nullptr) {
            return std::nullopt;
        }
        if (SlotState->Phase != InteractionSlotPhase::Free && World.Resolve(SlotState->User) != InteractorEntity) {
            Availability = InteractionAvailability::Disabled;
            if (!SlotDefinition->BusyReason.empty()) {
                DisabledReason = SlotDefinition->BusyReason;
            }
        }
    }

    const InteractionInputMode EffectiveInputMode =
        (Interactor.ToggleSustainedInteractions && Authored.DurationSec > 0.0f) ? InteractionInputMode::Toggle
                                                                                : Authored.InputMode;

    return EvaluatedActionEntry{
        .Option =
            InteractionOptionItem{
                .Action = Authored.Action,
                .Slot = Authored.Slot,
                .InputAction = Authored.InputAction,
                .Prompt = std::move(Prompt),
                .DisabledReason = std::move(DisabledReason),
                .Availability = Availability,
                .Priority = Authored.Priority,
                .DurationSec = Authored.DurationSec,
                .InputMode = EffectiveInputMode,
            },
        .SingleUse = Authored.SingleUse,
        .RequiresLineOfSight = Authored.RequiresLineOfSight,
        .DeclarationOrder = DeclarationOrder,
    };
}

[[nodiscard]] std::vector<EvaluatedActionEntry> EvaluateTargetActions(
    const InteractionWorld& World,
    world::EntityId InteractorEntity,
    const InteractorComponent& Interactor,
    world::EntityId TargetEntity
) {
    std::vector<EvaluatedActionEntry> Result;
    const auto* Interactable = TargetEntity.IsValid() ? World.TryGet<InteractableComponent>(TargetEntity) : nullptr;
    const auto* TargetRuntime =
        TargetEntity.IsValid() ? World.TryGet<InteractableRuntimeComponent>(TargetEntity) : nullptr;
    if (Interactable == nullptr || !Interactable->Enabled || TargetRuntime == nullptr) {
        return Result;
    }
    const auto* Affordances = World.TryGet<InteractorAffordancesComponent>(InteractorEntity);
    Result.reserve(Interactable->Actions.size());
    for (usize Index = 0; Index < Interactable->Actions.size(); ++Index) {
        if (std::optional<EvaluatedActionEntry> Evaluated = EvaluateSingleAction(
                World,
                InteractorEntity,
                Interactor,
                Affordances,
                TargetEntity,
                *Interactable,
                *TargetRuntime,
                Interactable->Actions[Index],
                Index
            )) {
            Result.push_back(std::move(*Evaluated));
        }
    }
    std::ranges::sort(Result, [](const EvaluatedActionEntry& First, const EvaluatedActionEntry& Second) {
        if (First.Option.Priority != Second.Option.Priority) {
            return First.Option.Priority > Second.Option.Priority;
        }
        return First.DeclarationOrder < Second.DeclarationOrder;
    });
    return Result;
}

[[nodiscard]] bool IsTargetWithinReachAndSight(
    const InteractionWorld& World,
    world::EntityId InteractorEntity,
    const world::GlobalTransformComponent& InteractorTransform,
    const InteractorComponent& Interactor,
    world::EntityId TargetEntity,
    bool RequiresLineOfSight
) {
    const auto* Interactable = World.TryGet<InteractableComponent>(TargetEntity);
    const auto* TargetTransform = World.TryGet<world::GlobalTransformComponent>(TargetEntity);
    if (Interactable == nullptr || !Interactable->Enabled || TargetTransform == nullptr) {
        return false;
    }
    const f64 AllowedReachM = static_cast<f64>(std::min(Interactor.ReachM, Interactable->MaxDistanceM));
    const auto* Collider = World.TryGet<physics::ColliderComponent>(TargetEntity);
    const core::WorldPosition64 ClosestPoint =
        ClosestTargetPoint(*TargetTransform, Collider, InteractorTransform.Position);
    if (ClosestPoint.DistanceTo(InteractorTransform.Position) > AllowedReachM) {
        return false;
    }
    if (RequiresLineOfSight &&
        !HasLineOfSightToTarget(
            World,
            InteractorEntity,
            InteractorTransform,
            Interactor,
            TargetEntity,
            *TargetTransform
        )) {
        return false;
    }
    return true;
}

void CompleteEvaluatedInteraction(
    InteractionWorld& World,
    world::EntityRef PlayerRef,
    world::EntityId InteractorEntity,
    world::EntityId TargetEntity,
    const EvaluatedActionEntry& Chosen,
    InteractorRuntimeComponent& InteractorRuntime
) {
    const auto* Interactable = World.TryGet<InteractableComponent>(TargetEntity);
    auto* TargetRuntime = World.TryGet<InteractableRuntimeComponent>(TargetEntity);
    if (Interactable == nullptr || TargetRuntime == nullptr) {
        return;
    }
    if (Chosen.SingleUse && !IsActionConsumed(TargetRuntime, Chosen.Option.Action)) {
        TargetRuntime->ConsumedActions.push_back(Chosen.Option.Action);
    }
    if (!Chosen.Option.Slot.IsEmpty()) {
        const InteractionSlotItem* SlotDefinition = FindInteractionSlot(*Interactable, Chosen.Option.Slot);
        InteractionSlotStateItem* SlotState = FindMutableSlotState(*TargetRuntime, Chosen.Option.Slot);
        if (SlotDefinition != nullptr && SlotState != nullptr) {
            if (SlotDefinition->HoldAfterComplete) {
                SlotState->Phase = InteractionSlotPhase::Occupied;
                SlotState->User = World.MakeRef(InteractorEntity);
            } else if (World.Resolve(SlotState->User) == InteractorEntity) {
                SlotState->Phase = InteractionSlotPhase::Free;
                SlotState->User = {};
            }
        }
    }
    World.WriteMessage(
        InteractionMessage{
            .Player = PlayerRef,
            .Interactor = World.MakeRef(InteractorEntity),
            .Target = World.MakeRef(TargetEntity),
            .Action = Chosen.Option.Action,
            .Slot = Chosen.Option.Slot,
        }
    );
    ResetProgressFields(InteractorRuntime);
}

void WriteFocusSummary(
    const InteractionWorld& World,
    world::EntityId TargetEntity,
    const std::vector<EvaluatedActionEntry>& Evaluated,
    u32 SelectedIndex,
    InteractorRuntimeComponent& Focus
) {
    Focus.Options.clear();
    if (!TargetEntity.IsValid() || Evaluated.empty()) {
        Focus.Focused = {};
        Focus.SelectedIndex = 0;
        Focus.SelectedAction = {};
        Focus.SelectedSlot = {};
        Focus.SelectedAvailability = InteractionAvailability::Hidden;
        Focus.Prompt.clear();
        Focus.DisabledReason.clear();
        return;
    }
    Focus.Focused = World.MakeRef(TargetEntity);
    Focus.Options.reserve(Evaluated.size());
    for (const EvaluatedActionEntry& Entry : Evaluated) {
        Focus.Options.push_back(Entry.Option);
    }
    const u32 ClampedIndex = std::min(SelectedIndex, static_cast<u32>(Focus.Options.size() - 1u));
    const InteractionOptionItem& Selected = Focus.Options[ClampedIndex];
    Focus.SelectedIndex = ClampedIndex;
    Focus.SelectedAction = Selected.Action;
    Focus.SelectedSlot = Selected.Slot;
    Focus.SelectedAvailability = Selected.Availability;
    Focus.Prompt = Selected.Prompt;
    Focus.DisabledReason =
        Selected.Availability == InteractionAvailability::Disabled ? Selected.DisabledReason : std::string{};
}

void BeginOrCompleteChosenInteraction(
    InteractionWorld& World,
    world::EntityRef PlayerRef,
    world::EntityId InteractorEntity,
    world::EntityId TargetEntity,
    const EvaluatedActionEntry& Chosen,
    core::StringId TriggeredInputAction,
    f32 FixedDeltaSec,
    InteractorRuntimeComponent& Focus
) {
    if (!Chosen.Option.Slot.IsEmpty()) {
        if (auto* TargetRuntime = World.TryGet<InteractableRuntimeComponent>(TargetEntity)) {
            InteractionSlotStateItem* SlotState = FindMutableSlotState(*TargetRuntime, Chosen.Option.Slot);
            if (SlotState == nullptr ||
                (SlotState->Phase != InteractionSlotPhase::Free &&
                 World.Resolve(SlotState->User) != InteractorEntity)) {
                return;
            }
            if (SlotState->Phase == InteractionSlotPhase::Free) {
                SlotState->Phase = InteractionSlotPhase::Claimed;
                SlotState->User = World.MakeRef(InteractorEntity);
            }
        }
    }

    if (Chosen.Option.DurationSec <= 0.0f) {
        CompleteEvaluatedInteraction(World, PlayerRef, InteractorEntity, TargetEntity, Chosen, Focus);
        return;
    }

    Focus.Focused = World.MakeRef(TargetEntity);
    Focus.Candidate = Focus.Focused;
    Focus.SelectedAction = Chosen.Option.Action;
    Focus.SelectedSlot = Chosen.Option.Slot;
    Focus.SelectedAvailability = Chosen.Option.Availability;
    Focus.Prompt = Chosen.Option.Prompt;
    Focus.DisabledReason.clear();
    Focus.InProgress = true;
    Focus.DurationSec = Chosen.Option.DurationSec;
    Focus.ElapsedSec = std::min(Chosen.Option.DurationSec, std::max(0.0f, FixedDeltaSec));
    Focus.ProgressFraction = std::clamp(Focus.ElapsedSec / Focus.DurationSec, 0.0f, 1.0f);
    Focus.ActivePlayer = PlayerRef;
    Focus.ActiveInputAction = TriggeredInputAction;
    Focus.ActiveToggleMode = Chosen.Option.InputMode == InteractionInputMode::Toggle;

    if (Focus.ElapsedSec + ProgressCompletionEpsilonSec >= Focus.DurationSec) {
        CompleteEvaluatedInteraction(World, PlayerRef, InteractorEntity, TargetEntity, Chosen, Focus);
    }
}

// Returns true when active progress stayed running (so this interactor is done for the tick).
[[nodiscard]] bool StepActiveProgress(
    InteractionWorld& World,
    world::EntityId InteractorEntity,
    const InteractorComponent& Interactor,
    const world::GlobalTransformComponent& InteractorTransform,
    InteractorRuntimeComponent& Focus,
    const PlayerInputs& Inputs,
    bool IsPaused,
    f32 FixedDeltaSec
) {
    if (!Focus.InProgress) {
        return false;
    }
    const world::EntityId TargetEntity = World.Resolve(Focus.Focused);
    if (IsPaused) {
        if (Interactor.CancelOnPause) {
            CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::Paused);
            return false;
        }
        const std::vector<EvaluatedActionEntry> LockedOptions =
            EvaluateTargetActions(World, InteractorEntity, Interactor, TargetEntity);
        u32 LockedIndex = 0;
        for (usize Index = 0; Index < LockedOptions.size(); ++Index) {
            if (LockedOptions[Index].Option.Action == Focus.SelectedAction &&
                LockedOptions[Index].Option.Slot == Focus.SelectedSlot) {
                LockedIndex = static_cast<u32>(Index);
                break;
            }
        }
        WriteFocusSummary(World, TargetEntity, LockedOptions, LockedIndex, Focus);
        return true;
    }

    if (!TargetEntity.IsValid() || !World.Has<InteractableComponent>(TargetEntity) ||
        !World.Get<InteractableComponent>(TargetEntity).Enabled) {
        CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::TargetUnavailable);
        return false;
    }

    const std::vector<EvaluatedActionEntry> LockedOptions =
        EvaluateTargetActions(World, InteractorEntity, Interactor, TargetEntity);
    const EvaluatedActionEntry* ActiveEntry = nullptr;
    u32 ActiveIndex = 0;
    for (usize Index = 0; Index < LockedOptions.size(); ++Index) {
        if (LockedOptions[Index].Option.Action == Focus.SelectedAction &&
            LockedOptions[Index].Option.Slot == Focus.SelectedSlot) {
            ActiveEntry = &LockedOptions[Index];
            ActiveIndex = static_cast<u32>(Index);
            break;
        }
    }
    if (ActiveEntry == nullptr || ActiveEntry->Option.Availability != InteractionAvailability::Available) {
        CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::ConditionFailed);
        return false;
    }
    if (!IsTargetWithinReachAndSight(
            World,
            InteractorEntity,
            InteractorTransform,
            Interactor,
            TargetEntity,
            ActiveEntry->RequiresLineOfSight
        )) {
        CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::OutOfReach);
        return false;
    }

    if (Focus.ActivePlayer.IsSet()) {
        const world::EntityId ExpectedPlayer = World.Resolve(Focus.ActivePlayer);
        const world::EntityId CurrentPlayer = FindControllingPlayer(World, InteractorEntity);
        const auto* Player = CurrentPlayer.IsValid() ? World.TryGet<PlayerComponent>(CurrentPlayer) : nullptr;
        if (!ExpectedPlayer.IsValid() || CurrentPlayer != ExpectedPlayer || Player == nullptr) {
            CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::ControlLost);
            return false;
        }
        const platform::ResolvedInputActions& PlayerInput = Inputs.ForPlayer(*Player);
        if (Focus.ActiveToggleMode) {
            if (!Focus.ActiveInputAction.IsEmpty() && PlayerInput.WasActionPressed(Focus.ActiveInputAction)) {
                CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::Canceled);
                return false;
            }
        } else if (Focus.ActiveInputAction.IsEmpty() || !PlayerInput.IsActionDown(Focus.ActiveInputAction)) {
            CancelActiveProgress(World, InteractorEntity, Focus, InteractionCancelReason::InputReleased);
            return false;
        }
    }

    Focus.ElapsedSec = std::min(Focus.DurationSec, Focus.ElapsedSec + std::max(0.0f, FixedDeltaSec));
    Focus.ProgressFraction =
        Focus.DurationSec > 0.0f ? std::clamp(Focus.ElapsedSec / Focus.DurationSec, 0.0f, 1.0f) : 1.0f;
    if (Focus.ElapsedSec + ProgressCompletionEpsilonSec >= Focus.DurationSec) {
        CompleteEvaluatedInteraction(World, Focus.ActivePlayer, InteractorEntity, TargetEntity, *ActiveEntry, Focus);
        return false;
    }
    WriteFocusSummary(World, TargetEntity, LockedOptions, ActiveIndex, Focus);
    return true;
}

[[nodiscard]] u32 ChooseSelectedOptionIndex(
    const std::vector<EvaluatedActionEntry>& Evaluated,
    bool SameTargetAsBefore,
    core::StringId PreviousAction,
    core::StringId PreviousSlot
) noexcept {
    if (SameTargetAsBefore && !PreviousAction.IsEmpty()) {
        for (usize Index = 0; Index < Evaluated.size(); ++Index) {
            if (Evaluated[Index].Option.Action == PreviousAction && Evaluated[Index].Option.Slot == PreviousSlot) {
                return static_cast<u32>(Index);
            }
        }
    }
    for (usize Index = 0; Index < Evaluated.size(); ++Index) {
        if (Evaluated[Index].Option.Availability == InteractionAvailability::Available) {
            return static_cast<u32>(Index);
        }
    }
    return 0;
}

[[nodiscard]] bool TryRunQueuedInteractRequest(
    InteractionWorld& World,
    const std::vector<InteractRequest>& QueuedRequests,
    world::EntityId InteractorEntity,
    const InteractorComponent& Interactor,
    const world::GlobalTransformComponent& InteractorTransform,
    f32 FixedDeltaSec,
    InteractorRuntimeComponent& Focus
) {
    for (const InteractRequest& Request : QueuedRequests) {
        if (World.Resolve(Request.Interactor) != InteractorEntity) {
            continue;
        }
        const world::EntityId TargetEntity = World.Resolve(Request.Target);
        if (!TargetEntity.IsValid()) {
            continue;
        }
        const std::vector<EvaluatedActionEntry> Evaluated =
            EvaluateTargetActions(World, InteractorEntity, Interactor, TargetEntity);
        const EvaluatedActionEntry* Chosen = nullptr;
        u32 ChosenIndex = 0;
        if (Request.Action.IsEmpty()) {
            for (usize Index = 0; Index < Evaluated.size(); ++Index) {
                const EvaluatedActionEntry& Entry = Evaluated[Index];
                if (Entry.Option.Availability == InteractionAvailability::Available &&
                    (Request.Slot.IsEmpty() || Entry.Option.Slot == Request.Slot)) {
                    Chosen = &Entry;
                    ChosenIndex = static_cast<u32>(Index);
                    break;
                }
            }
        } else {
            for (usize Index = 0; Index < Evaluated.size(); ++Index) {
                const EvaluatedActionEntry& Entry = Evaluated[Index];
                if (Entry.Option.Action == Request.Action &&
                    (Request.Slot.IsEmpty() || Entry.Option.Slot == Request.Slot)) {
                    Chosen = &Entry;
                    ChosenIndex = static_cast<u32>(Index);
                    break;
                }
            }
        }
        if (Chosen == nullptr || Chosen->Option.Availability != InteractionAvailability::Available) {
            continue;
        }
        if (!IsTargetWithinReachAndSight(
                World,
                InteractorEntity,
                InteractorTransform,
                Interactor,
                TargetEntity,
                Chosen->RequiresLineOfSight
            )) {
            continue;
        }
        world::EntityRef PlayerRef = Request.Player;
        if (!PlayerRef.IsSet()) {
            const world::EntityId Controlling = FindControllingPlayer(World, InteractorEntity);
            if (Controlling.IsValid()) {
                PlayerRef = World.MakeRef(Controlling);
            }
        }
        WriteFocusSummary(World, TargetEntity, Evaluated, ChosenIndex, Focus);
        BeginOrCompleteChosenInteraction(
            World,
            PlayerRef,
            InteractorEntity,
            TargetEntity,
            *Chosen,
            {},
            FixedDeltaSec,
            Focus
        );
        return true;
    }
    return false;
}

void StepSingleInteractor(
    InteractionWorld& World,
    world::EntityId InteractorEntity,
    const std::vector<InteractRequest>& QueuedRequests,
    const PlayerInputs& Inputs,
    bool IsPaused,
    f32 FixedDeltaSec
) {
    const auto* Interactor = World.TryGet<InteractorComponent>(InteractorEntity);
    auto* Focus = World.TryGet<InteractorRuntimeComponent>(InteractorEntity);
    const auto* Transform = World.TryGet<world::GlobalTransformComponent>(InteractorEntity);
    if (Interactor == nullptr || Focus == nullptr || Transform == nullptr) {
        return;
    }

    const world::EntityId PreviousFocused = World.Resolve(Focus->Focused);
    const core::StringId PreviousAction = Focus->SelectedAction;
    const core::StringId PreviousSlot = Focus->SelectedSlot;

    if (StepActiveProgress(World, InteractorEntity, *Interactor, *Transform, *Focus, Inputs, IsPaused, FixedDeltaSec)) {
        return;
    }

    const world::EntityId CandidateEntity = World.Resolve(Focus->Candidate);
    std::vector<EvaluatedActionEntry> Evaluated =
        EvaluateTargetActions(World, InteractorEntity, *Interactor, CandidateEntity);

    const world::EntityId PlayerEntity = FindControllingPlayer(World, InteractorEntity);
    const auto* Player = PlayerEntity.IsValid() ? World.TryGet<PlayerComponent>(PlayerEntity) : nullptr;

    u32 SelectedIndex = ChooseSelectedOptionIndex(
        Evaluated,
        CandidateEntity.IsValid() && CandidateEntity == PreviousFocused,
        PreviousAction,
        PreviousSlot
    );
    if (!IsPaused && Player != nullptr && Evaluated.size() > 1u && !Interactor->CycleAction.IsEmpty() &&
        Inputs.ForPlayer(*Player).WasActionPressed(Interactor->CycleAction)) {
        SelectedIndex = (SelectedIndex + 1u) % static_cast<u32>(Evaluated.size());
    }
    WriteFocusSummary(World, CandidateEntity, Evaluated, SelectedIndex, *Focus);

    if (IsPaused) {
        return;
    }
    if (TryRunQueuedInteractRequest(
            World,
            QueuedRequests,
            InteractorEntity,
            *Interactor,
            *Transform,
            FixedDeltaSec,
            *Focus
        )) {
        if (!Focus->InProgress && CandidateEntity.IsValid()) {
            const std::vector<EvaluatedActionEntry> Refreshed =
                EvaluateTargetActions(World, InteractorEntity, *Interactor, CandidateEntity);
            const u32 RefreshedIndex =
                ChooseSelectedOptionIndex(Refreshed, true, Focus->SelectedAction, Focus->SelectedSlot);
            WriteFocusSummary(World, CandidateEntity, Refreshed, RefreshedIndex, *Focus);
        }
        return;
    }

    if (Player == nullptr || !CandidateEntity.IsValid() || Evaluated.empty()) {
        return;
    }

    const platform::ResolvedInputActions& PlayerInput = Inputs.ForPlayer(*Player);
    const EvaluatedActionEntry* Triggered = nullptr;
    u32 TriggeredIndex = SelectedIndex;
    const EvaluatedActionEntry& CurrentChoice = Evaluated[SelectedIndex];
    if (CurrentChoice.Option.Availability == InteractionAvailability::Available &&
        !CurrentChoice.Option.InputAction.IsEmpty() && PlayerInput.WasActionPressed(CurrentChoice.Option.InputAction)) {
        Triggered = &CurrentChoice;
    } else {
        for (usize Index = 0; Index < Evaluated.size(); ++Index) {
            const EvaluatedActionEntry& Entry = Evaluated[Index];
            if (Entry.Option.Availability != InteractionAvailability::Available || Entry.Option.InputAction.IsEmpty() ||
                Entry.Option.InputAction == CurrentChoice.Option.InputAction) {
                continue;
            }
            if (PlayerInput.WasActionPressed(Entry.Option.InputAction)) {
                Triggered = &Entry;
                TriggeredIndex = static_cast<u32>(Index);
                break;
            }
        }
    }

    if (Triggered == nullptr) {
        return;
    }
    if (!IsTargetWithinReachAndSight(
            World,
            InteractorEntity,
            *Transform,
            *Interactor,
            CandidateEntity,
            Triggered->RequiresLineOfSight
        )) {
        return;
    }

    if (TriggeredIndex != SelectedIndex) {
        WriteFocusSummary(World, CandidateEntity, Evaluated, TriggeredIndex, *Focus);
    }
    BeginOrCompleteChosenInteraction(
        World,
        World.MakeRef(PlayerEntity),
        InteractorEntity,
        CandidateEntity,
        *Triggered,
        Triggered->Option.InputAction,
        FixedDeltaSec,
        *Focus
    );
    if (!Focus->InProgress) {
        const std::vector<EvaluatedActionEntry> Refreshed =
            EvaluateTargetActions(World, InteractorEntity, *Interactor, CandidateEntity);
        const u32 RefreshedIndex =
            ChooseSelectedOptionIndex(Refreshed, true, Focus->SelectedAction, Focus->SelectedSlot);
        WriteFocusSummary(World, CandidateEntity, Refreshed, RefreshedIndex, *Focus);
    }
}

void StepInteraction(InteractionWorld& World) {
    World.Each<InteractableComponent, InteractableRuntimeComponent>([&](world::EntityId /*Entity*/,
                                                                        const InteractableComponent& Interactable,
                                                                        InteractableRuntimeComponent& Runtime) {
        SyncInteractableSlots(World, Interactable, Runtime);
    });

    ApplySlotRequests(World);

    for (const InteractionCancelRequest& Cancel : World.TakeRequests<InteractionCancelRequest>()) {
        const world::EntityId InteractorEntity = World.Resolve(Cancel.Interactor);
        auto* Runtime =
            InteractorEntity.IsValid() ? World.TryGet<InteractorRuntimeComponent>(InteractorEntity) : nullptr;
        if (Runtime != nullptr && Runtime->InProgress) {
            CancelActiveProgress(World, InteractorEntity, *Runtime, InteractionCancelReason::Canceled);
        }
    }

    const std::vector<InteractRequest> QueuedRequests = World.TakeRequests<InteractRequest>();
    const PlayerInputs& Inputs = World.GetResource<PlayerInputs>();
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const bool IsPaused = Time.IsPaused();

    struct OrderedInteractor {
        world::EntityId Entity{};
        core::Uuid Uuid{};
    };
    std::vector<OrderedInteractor> Ordered;
    World.Each<InteractorComponent, InteractorRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const InteractorComponent& /*Interactor*/,
            const InteractorRuntimeComponent& /*Focus*/,
            const world::GlobalTransformComponent& /*Transform*/) {
            Ordered.push_back(OrderedInteractor{.Entity = Entity, .Uuid = World.GetUuid(Entity)});
        }
    );
    std::ranges::sort(Ordered, {}, &OrderedInteractor::Uuid);

    for (const OrderedInteractor& Entry : Ordered) {
        StepSingleInteractor(World, Entry.Entity, QueuedRequests, Inputs, IsPaused, Time.DeltaSec);
    }
}

}  // namespace

core::Result<void> AddInteractionSystems(world::SystemScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.interaction_candidates", .Stage = world::SystemStage::PostPhysics},
                &StepInteractionCandidates,
                GameplayWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.interaction", .Stage = world::SystemStage::PostPhysics},
            &StepInteraction,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
