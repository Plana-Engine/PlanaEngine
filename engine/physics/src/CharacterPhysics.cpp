#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/core/EnumNames.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

core::GroundMoveLimits GroundMoveLimitsOf(const CharacterControllerComponent& Character) {
    return core::GroundMoveLimits{
        .AccelerationMps2 = Character.GroundAccelerationMps2,
        .DecelerationMps2 = Character.GroundDecelerationMps2,
        .TurnRateRadPerSec = glm::radians(Character.TurnSpeedDegPerSec),
        .TurnFrictionPerSec = Character.GroundTurnFrictionPerSec,
        .FaceBeforeAccelerating = Character.FaceBeforeAccelerating,
    };
}

namespace {

// Radius and HalfHeight come from CharacterControllerComponent, whose declared ranges keep them above Jolt's minimum.
[[nodiscard]] JPH::RefConst<JPH::Shape> BuildFootAnchoredCapsule(JoltSimulationState& Sim, f32 Radius, f32 HalfHeight) {
    const SurfacePhysicsMaterial* CharacterMaterial =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();

    JPH::CapsuleShapeSettings CapSettings(HalfHeight, Radius, CharacterMaterial);
    auto CapResult = CapSettings.Create();
    JPH::RotatedTranslatedShapeSettings OffsetSettings(
        JPH::Vec3(0.0f, HalfHeight + Radius, 0.0f),
        JPH::Quat::sIdentity(),
        CapResult.Get()
    );
    return OffsetSettings.Create().Get();
}

}  // namespace

const core::TypeDescriptor& CharacterControllerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerComponent>(
            "CharacterController",
            "Capsule character movement (Jolt CharacterVirtual): wall sliding, steps, slope limit"
        )
            .Requires<world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &CharacterControllerComponent::Enabled)
            .Field("CapsuleRadiusM", &CharacterControllerComponent::CapsuleRadiusM)
            .Range(0.08, 2.0)
            .Step(0.01)
            .Field("StandingCapsuleHalfHeightM", &CharacterControllerComponent::StandingCapsuleHalfHeightM)
            .Range(0.1, 3.0)
            .Step(0.01)
            .Field("CrouchCapsuleHalfHeightM", &CharacterControllerComponent::CrouchCapsuleHalfHeightM)
            .Range(0.05, 3.0)
            .Step(0.01)
            .Field("CharacterMassKg", &CharacterControllerComponent::CharacterMassKg)
            .AtLeast(5.0)
            .Step(1.0)
            .Field("MaxPushStrengthN", &CharacterControllerComponent::MaxPushStrengthN)
            .AtLeast(10.0)
            .Step(10.0)
            .Field("WalkSpeedMps", &CharacterControllerComponent::WalkSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("SprintSpeedMps", &CharacterControllerComponent::SprintSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("CrouchSpeedMps", &CharacterControllerComponent::CrouchSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("GroundAccelerationMps2", &CharacterControllerComponent::GroundAccelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("GroundDecelerationMps2", &CharacterControllerComponent::GroundDecelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("AirControlAccelerationMps2", &CharacterControllerComponent::AirControlAccelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("GroundTurnFrictionPerSec", &CharacterControllerComponent::GroundTurnFrictionPerSec)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("FaceBeforeAccelerating", &CharacterControllerComponent::FaceBeforeAccelerating)
            .Field("JumpVelocityMps", &CharacterControllerComponent::JumpVelocityMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("CoyoteTimeSec", &CharacterControllerComponent::CoyoteTimeSec)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("JumpBufferTimeSec", &CharacterControllerComponent::JumpBufferTimeSec)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("JumpTakeoffDelaySec", &CharacterControllerComponent::JumpTakeoffDelaySec)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("GravityScale", &CharacterControllerComponent::GravityScale)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("MaxSlopeAngleDeg", &CharacterControllerComponent::MaxSlopeAngleDeg)
            .Range(15.0, 80.0)
            .Step(0.5)
            .Field("MaxStepHeightM", &CharacterControllerComponent::MaxStepHeightM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("StickToFloorStepDownM", &CharacterControllerComponent::StickToFloorStepDownM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("PerchRadiusM", &CharacterControllerComponent::PerchRadiusM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("TurnSpeedDegPerSec", &CharacterControllerComponent::TurnSpeedDegPerSec)
            .AtLeast(0.0)
            .Step(5.0)
            .Field("TurnFollowsAnimationBlend", &CharacterControllerComponent::TurnFollowsAnimationBlend)
            .Range(0.0, 1.0)
            .Step(0.05)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterMoveInputComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterMoveInputComponent>(
            "CharacterMoveInput",
            "Where the game or an AI asks a character to move this tick (physics reads it; none: it stands still)"
        )
            .Requires<CharacterControllerComponent>()
            .Field("MoveInput", &CharacterMoveInputComponent::MoveInput)
            .Transient()
            .Field("ReferenceYawRad", &CharacterMoveInputComponent::ReferenceYawRad)
            .Transient()
            .Field("MoveSpeedMps", &CharacterMoveInputComponent::MoveSpeedMps)
            .Transient()
            .AtLeast(0.0)
            .Step(0.05)
            .Field("Crouch", &CharacterMoveInputComponent::Crouch)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterExternalControlComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterExternalControlComponent>(
            "CharacterExternalControl",
            "While present, physics leaves the character alone and other gameplay logic moves its Transform"
        )
            .Requires<CharacterControllerComponent>()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterControllerRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerRuntimeComponent>(
            "CharacterControllerRuntime",
            "Character movement physics produced (runtime only, added by physics): state, velocity, ground, timers"
        )
            .MarkRuntimeOnly()
            .EnumField("State", &CharacterControllerRuntimeComponent::State)
            .Field("VelocityMps", &CharacterControllerRuntimeComponent::VelocityMps)
            .Field("HorizontalSpeedMps", &CharacterControllerRuntimeComponent::HorizontalSpeedMps)
            .Field("IsGrounded", &CharacterControllerRuntimeComponent::IsGrounded)
            .Field("SteppingDown", &CharacterControllerRuntimeComponent::SteppingDown)
            .EnumField("GroundSurface", &CharacterControllerRuntimeComponent::GroundSurface)
            .Field("CoyoteTimerSec", &CharacterControllerRuntimeComponent::CoyoteTimerSec)
            .Field("JumpBufferTimerSec", &CharacterControllerRuntimeComponent::JumpBufferTimerSec)
            .Field("JumpTakeoffTimerSec", &CharacterControllerRuntimeComponent::JumpTakeoffTimerSec)
            .Field("UsingCrouchShape", &CharacterControllerRuntimeComponent::UsingCrouchShape)
            .Field("BlockedVelocityMps", &CharacterControllerRuntimeComponent::BlockedVelocityMps)
            .Build();
    return Descriptor;
}

namespace {

// A rounded capsule foot also touches a ledge edge on the way up, and Jolt reports that as ground. Standing needs the
// character to not be moving away from what it touches, or it could jump again in mid-air.
[[nodiscard]] bool IsStandingOnGround(const JPH::CharacterVirtual& Character) {
    constexpr f32 MaxSeparationSpeedMps = 0.1f;  // Rounding noise, the same tolerance as Jolt's character sample.
    return Character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround &&
        Character.GetLinearVelocity().GetY() - Character.GetGroundVelocity().GetY() < MaxSeparationSpeedMps;
}

[[nodiscard]] f32 FacingStepFollowingAnimation(f32 RemainingRad, f32 OwnStepRad, f32 AnimationTurnRad, f32 Blend) {
    constexpr f32 MinOwnTurnShare = 0.1f;
    constexpr f32 ReversalRad = std::numbers::pi_v<f32> * 0.75f;
    f32 AnimationStepRad = AnimationTurnRad;
    if (AnimationTurnRad * RemainingRad >= 0.0f) {
        AnimationStepRad = std::clamp(AnimationTurnRad, std::min(0.0f, RemainingRad), std::max(0.0f, RemainingRad));
    } else if (std::abs(RemainingRad) < ReversalRad) {
        AnimationStepRad = 0.0f;
    }
    const f32 StepRad = OwnStepRad + (AnimationStepRad - OwnStepRad) * std::clamp(Blend, 0.0f, 1.0f);
    const f32 FloorRad = OwnStepRad * MinOwnTurnShare;
    if (StepRad * RemainingRad >= 0.0f && std::abs(StepRad) < std::abs(FloorRad)) {
        return FloorRad;
    }
    return StepRad;
}

[[nodiscard]] core::Vec3 MoveDirectionFollowingFacing(
    const core::Vec3& MoveDirection,
    const core::Quat& Rotation,
    f32 Blend
) {
    const core::Vec3 LocalInput = glm::inverse(SafeNormalizeQuat(Rotation)) * MoveDirection;
    const f32 OffRad = core::YawOf(LocalInput);
    if (std::abs(OffRad) > std::numbers::pi_v<f32> * 0.5f) {
        return MoveDirection;
    }
    const f32 KeptRad = OffRad * (1.0f - std::clamp(Blend, 0.0f, 1.0f));
    const f32 Length = glm::length(core::Vec2{MoveDirection.x, MoveDirection.z});
    return SafeNormalizeQuat(Rotation) * (core::YawForward(KeptRad) * Length);
}

[[nodiscard]] f32 MaxSlopeAngleRad(const CharacterControllerComponent& Character) {
    return core::ToRadians(Character.MaxSlopeAngleDeg).Value;
}

// True when the character stands only on a ledge edge under the rim of its round capsule bottom, with its axis more
// than PerchRadiusM past the edge and no ground under the axis. Jolt counts such a contact as ground (the ledge top is
// flat), so the character would hang in the air beside the ledge; it is treated as not standing and slides off.
// Unreal does the same with its perch radius. Steering onto the ledge keeps it standing, so the capsule can still ride
// up onto a low ledge.
[[nodiscard]] bool IsPerchedOnEdge(
    const JoltSimulationState& Sim,
    const JPH::CharacterVirtual& Character,
    const CharacterControllerComponent& Tuning,
    const core::Vec3& MoveDirection,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    if (Character.GetGroundState() != JPH::CharacterBase::EGroundState::OnGround) {
        return false;
    }
    const JPH::Vec3 ToContact = JPH::Vec3(Character.GetGroundPosition() - Character.GetPosition());
    const core::Vec3 HorizontalToContact{ToContact.GetX(), 0.0f, ToContact.GetZ()};
    if (glm::length(HorizontalToContact) <= Tuning.PerchRadiusM ||
        glm::dot(MoveDirection, HorizontalToContact) > 0.0f) {
        return false;
    }
    constexpr f32 GapMarginM = 0.05f;
    const f32 RadiusM = Tuning.CapsuleRadiusM;
    const f32 MaxGroundGapM = RadiusM * (1.0f / std::cos(MaxSlopeAngleRad(Tuning)) - 1.0f) + GapMarginM;
    const JPH::RRayCast Ray(
        Character.GetPosition() + JPH::Vec3(0.0f, RadiusM, 0.0f),
        JPH::Vec3(0.0f, -(RadiusM + MaxGroundGapM), 0.0f)
    );
    JPH::RayCastResult Hit{};
    return !Sim.JoltSystem.GetNarrowPhaseQuery()
                .CastRay(Ray, Hit, JPH::BroadPhaseLayerFilter{}, ObjectFilter, BodyFilter);
}

void SyncCharacterPresence(JoltSimulationState& Sim, TrackedCharacterRecord& Record, bool ActiveInWorld) {
    if (Record.Character == nullptr) {
        return;
    }
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const JPH::BodyID InnerId = Record.Character->GetInnerBodyID();

    if (!ActiveInWorld) {
        if (Record.RegisteredInVsCharacter) {
            Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
            Record.RegisteredInVsCharacter = false;
        }
        Record.Character->SetInnerBodyShape(Sim.EmptyCharacterShape.GetPtr());
        if (!InnerId.IsInvalid() && BodyInterface.IsActive(InnerId)) {
            BodyInterface.DeactivateBody(InnerId);
        }
        return;
    }

    if (!Record.RegisteredInVsCharacter) {
        Sim.CharacterVsCharacter.Add(Record.Character.GetPtr());
        Record.RegisteredInVsCharacter = true;
    }
    const JPH::Shape* TargetShape =
        Record.AppliedCrouchShape ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
    if (Record.Character->GetShape() != TargetShape ||
        (!InnerId.IsInvalid() && BodyInterface.GetShape(InnerId) != TargetShape)) {
        Record.Character->SetInnerBodyShape(TargetShape);
    }
    if (!InnerId.IsInvalid() && !BodyInterface.IsActive(InnerId)) {
        BodyInterface.ActivateBody(InnerId);
    }
}

}  // namespace

void DestroyTrackedCharacter(JoltSimulationState& Sim, world::EntityId Entity) {
    if (!Entity.IsValid()) {
        return;
    }
    const auto Found = Sim.CharactersByEntity.find(Entity);
    if (Found == Sim.CharactersByEntity.end()) {
        return;
    }

    TrackedCharacterRecord& Record = *Found->second;
    if (Record.RegisteredInVsCharacter && Record.Character != nullptr) {
        Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
        Record.RegisteredInVsCharacter = false;
    }
    Record.Character = nullptr;
    if (const auto BodyIt = Sim.BodiesByEntity.find(Entity);
        BodyIt != Sim.BodiesByEntity.end() && BodyIt->second.Owner == BodyOwnerKind::CharacterInner) {
        Sim.BodiesByEntity.erase(BodyIt);
    }
    Sim.CharactersByEntity.erase(Found);
}

void DestroyAllTrackedCharacters(JoltSimulationState& Sim) {
    while (!Sim.CharactersByEntity.empty()) {
        DestroyTrackedCharacter(Sim, Sim.CharactersByEntity.begin()->first);
    }
    Sim.NextCharacterId = 1u;
}

void SyncCharactersFromWorld(JoltSimulationState& Sim, CharacterSourceWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncCharactersFromWorld");

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<world::EntityId> Stale;
    for (const auto& [Entity, _] : Sim.CharactersByEntity) {
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
        if (!TargetWorld.IsAlive(Entity) || Transform == nullptr || Character == nullptr || !Character->Enabled) {
            Stale.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Stale) {
        DestroyTrackedCharacter(Sim, Entity);
    }

    const u32 CharacterCollideMask = (1u << CompiledPhysicsLayers::DefaultIndex);
    const MaskedObjectLayerFilter ObjectFilter(CharacterCollideMask);

    TargetWorld.Each<world::TransformComponent, CharacterControllerComponent, CharacterControllerRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const CharacterControllerComponent& Character,
            const CharacterControllerRuntimeComponent& CharacterRun) {
            if (!Character.Enabled) {
                return;
            }
            const bool ExternallyControlled = TargetWorld.Has<CharacterExternalControlComponent>(Entity);
            const core::Quat SafeRotation = SafeNormalizeQuat(Transform.Rotation);

            auto ExistingIt = Sim.CharactersByEntity.find(Entity);
            if (ExistingIt == Sim.CharactersByEntity.end()) {
                if (const auto OldBodyIt = Sim.BodiesByEntity.find(Entity); OldBodyIt != Sim.BodiesByEntity.end()) {
                    if (OldBodyIt->second.Owner == BodyOwnerKind::StandaloneCollider &&
                        !OldBodyIt->second.BodyId.IsInvalid()) {
                        BodyInterface.RemoveBody(OldBodyIt->second.BodyId);
                        BodyInterface.DestroyBody(OldBodyIt->second.BodyId);
                    }
                    Sim.BodiesByEntity.erase(OldBodyIt);
                }

                auto Record = std::make_unique<TrackedCharacterRecord>();
                Record->Entity = Entity;
                Record->ActiveTuning = Character;
                Record->StandingShape =
                    BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.StandingCapsuleHalfHeightM);
                Record->CrouchingShape =
                    BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.CrouchCapsuleHalfHeightM);
                Record->LastPosition = Transform.Position;
                Record->LastRotation = SafeRotation;
                Record->CachedState = CharacterRun.State;
                Record->CachedGrounded = CharacterRun.IsGrounded;

                Record->AppliedCrouchShape = CharacterRun.UsingCrouchShape;
                const JPH::RefConst<JPH::Shape> InitialShape =
                    Record->AppliedCrouchShape ? Record->CrouchingShape : Record->StandingShape;

                JPH::CharacterVirtualSettings CharacterSettings;
                CharacterSettings.mID = JPH::CharacterID(Sim.NextCharacterId++);
                CharacterSettings.mShape = InitialShape;
                const bool InitiallyActive = !ExternallyControlled &&
                    (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                    (CharacterRun.State != CharacterMovementState::Ragdoll);
                CharacterSettings.mInnerBodyShape = InitiallyActive ? InitialShape : Sim.EmptyCharacterShape;
                CharacterSettings.mInnerBodyLayer =
                    EncodeObjectLayer(CompiledPhysicsLayers::CharacterIndex, /*IsMoving=*/true);
                CharacterSettings.mMass = Character.CharacterMassKg;
                CharacterSettings.mMaxStrength = Character.MaxPushStrengthN;
                CharacterSettings.mMaxSlopeAngle = MaxSlopeAngleRad(Character);
                CharacterSettings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -Character.CapsuleRadiusM);
                CharacterSettings.mEnhancedInternalEdgeRemoval = true;

                Record->Character = new JPH::CharacterVirtual(
                    &CharacterSettings,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(SafeRotation),
                    Entity.Pack64(),
                    &Sim.JoltSystem
                );
                if (InitiallyActive) {
                    Record->Character->SetLinearVelocity(ToJoltVec3(CharacterRun.VelocityMps));
                }
                Record->Character->SetListener(&Sim.CharacterContactCollector);
                Record->Character->SetCharacterVsCharacterCollision(&Sim.CharacterVsCharacter);

                const JPH::BodyID InnerId = Record->Character->GetInnerBodyID();
                if (!InnerId.IsInvalid()) {
                    BodyInterface.SetUserData(InnerId, Entity.Pack64());
                    {
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), InnerId);
                        if (Lock.Succeeded()) {
                            Lock.GetBody().SetAllowSleeping(false);
                        }
                    }
                    Sim.BodiesByEntity[Entity] = TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = InnerId,
                        .MotionKind = BodyMotionKind::Kinematic,
                        .Layer = CharacterPhysicsLayer,
                        .LayerIndex = CompiledPhysicsLayers::CharacterIndex,
                        .Surface = SurfaceType::Character,
                        .Owner = BodyOwnerKind::CharacterInner,
                        .LastPosition = Transform.Position,
                        .LastRotation = SafeRotation,
                    };
                }

                SyncCharacterPresence(
                    Sim,
                    *Record,
                    !ExternallyControlled && (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                        (CharacterRun.State != CharacterMovementState::Ragdoll)
                );
                Sim.CharactersByEntity.emplace(Entity, std::move(Record));
                return;
            }

            TrackedCharacterRecord& Record = *ExistingIt->second;
            Record.CachedState = CharacterRun.State;
            Record.CachedGrounded = CharacterRun.IsGrounded;

            const bool ActiveInPhysics = !ExternallyControlled &&
                (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                (CharacterRun.State != CharacterMovementState::Ragdoll);

            if (Record.ActiveTuning != Character) {
                Record.ActiveTuning = Character;
                Record.StandingShape =
                    BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.StandingCapsuleHalfHeightM);
                Record.CrouchingShape =
                    BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.CrouchCapsuleHalfHeightM);
                if (Record.Character != nullptr) {
                    Record.Character->SetMass(Character.CharacterMassKg);
                    Record.Character->SetMaxStrength(Character.MaxPushStrengthN);
                    Record.Character->SetMaxSlopeAngle(MaxSlopeAngleRad(Character));
                    Record.Character->SetSupportingVolume(JPH::Plane(JPH::Vec3::sAxisY(), -Character.CapsuleRadiusM));
                    const JPH::Shape* TargetShape =
                        Record.AppliedCrouchShape ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
                    const QueryBodyExclusionFilter BodyFilter(
                        PhysicsQueryFilter{.IgnoreSensors = true},
                        Record.Character->GetInnerBodyID()
                    );
                    (void)Record.Character->SetShape(
                        TargetShape,
                        FLT_MAX,
                        JPH::BroadPhaseLayerFilter{},
                        ObjectFilter,
                        BodyFilter,
                        JPH::ShapeFilter{},
                        *Sim.TempAllocator
                    );
                    SyncCharacterPresence(Sim, Record, ActiveInPhysics);
                }
            }
        }
    );
}

namespace {

// The character requests taken this tick, merged per entity.
struct CharacterStepRequests {
    std::set<world::EntityId> Jumps;
    std::map<world::EntityId, CharacterRootMotionRequest> RootMotions;
    std::map<world::EntityId, f32> Turns;
};

[[nodiscard]] CharacterStepRequests TakeCharacterStepRequests(CharacterStepWorld& TargetWorld) {
    CharacterStepRequests Requests;
    for (const CharacterJumpRequest& Jump : TargetWorld.TakeRequests<CharacterJumpRequest>()) {
        Requests.Jumps.insert(TargetWorld.Resolve(Jump.Target));
    }
    for (const CharacterRootMotionRequest& Motion : TargetWorld.TakeRequests<CharacterRootMotionRequest>()) {
        CharacterRootMotionRequest& Sum = Requests.RootMotions[TargetWorld.Resolve(Motion.Target)];
        Sum.WorldDeltaM += Motion.WorldDeltaM;
        Sum.YawDeltaRad += Motion.YawDeltaRad;
    }
    for (const CharacterAnimationTurnRequest& Turn : TargetWorld.TakeRequests<CharacterAnimationTurnRequest>()) {
        Requests.Turns[TargetWorld.Resolve(Turn.Target)] += Turn.YawDeltaRad;
    }
    return Requests;
}

// Moves the Jolt character to the entity's transform (something other than the character physics moved the entity).
void SnapCharacterToTransform(CharacterStepWorld& TargetWorld, TrackedCharacterRecord& Record, bool StopMotion) {
    if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
        Record.LastPosition = Transform->Position;
        Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
        Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
        Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
        if (StopMotion) {
            Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
        }
    }
}

// Keeps a character the physics does not move this tick (ragdoll, outside control) out of the world, following its
// transform.
void ParkCharacter(
    CharacterStepWorld& TargetWorld,
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    bool StopMotion
) {
    CharacterRun.HorizontalSpeedMps = 0.0f;
    CharacterRun.IsGrounded = false;
    CharacterRun.SteppingDown = false;
    SyncCharacterPresence(Sim, Record, false);
    SnapCharacterToTransform(TargetWorld, Record, StopMotion);
    Record.CachedState = CharacterRun.State;
    Record.CachedGrounded = false;
}

// Counts down the get-up after a ragdoll; when it ends the character is grounded and the ragdoll inactive.
void AdvanceRagdollRecovery(
    CharacterStepWorld& TargetWorld,
    world::EntityId Entity,
    CharacterControllerRuntimeComponent& CharacterRun,
    f32 DeltaSec
) {
    CharacterRun.StateTimerSec += DeltaSec;
    const f32 RecoverDuration = std::max(0.05f, CharacterRun.RecoveryDurationSec);
    if (CharacterRun.StateTimerSec < RecoverDuration) {
        return;
    }
    CharacterRun.State = CharacterMovementState::Grounded;
    CharacterRun.StateTimerSec = 0.0f;
    if (auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity)) {
        if (RagdollRun->IsRecovering()) {
            RagdollRun->State = RagdollState::Inactive;
        }
    }
}

// The move input as a world direction around the reference yaw, and its strength (0..1).
struct CharacterMoveDirection {
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    f32 ClampedMagnitude = 0.0f;
};

[[nodiscard]] CharacterMoveDirection ResolveMoveDirection(
    const CharacterMoveInputComponent& MoveIntent,
    bool IsRecoveringRagdoll
) {
    const f32 ReferenceYaw = MoveIntent.ReferenceYawRad.Value;
    const core::Vec3 ForwardBasis = core::YawForward(ReferenceYaw);
    const core::Vec3 RightBasis = core::YawRight(ReferenceYaw);
    const core::Vec2 EffectiveMoveInput = IsRecoveringRagdoll ? core::Vec2{0.0f, 0.0f} : MoveIntent.MoveInput;
    CharacterMoveDirection Move;
    Move.Direction = RightBasis * EffectiveMoveInput.x + ForwardBasis * EffectiveMoveInput.y;
    const f32 InputMagnitude = glm::length(Move.Direction);
    Move.ClampedMagnitude = std::clamp(InputMagnitude, 0.0f, 1.0f);
    if (InputMagnitude > 1e-4f) {
        Move.Direction /= InputMagnitude;
    } else {
        Move.Direction = core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return Move;
}

// Runs a jump press through the take-off delay (a press on the ground waits for it) into the jump buffer.
void UpdateJumpTimers(
    CharacterControllerRuntimeComponent& CharacterRun,
    const CharacterControllerComponent& Tuning,
    bool Pressed,
    bool OnSupportedGround,
    f32 DeltaSec
) {
    const bool StartsPushOff =
        Pressed && OnSupportedGround && Tuning.JumpTakeoffDelaySec > 0.0f && CharacterRun.JumpTakeoffTimerSec <= 0.0f;
    bool BufferJump = Pressed && !StartsPushOff && CharacterRun.JumpTakeoffTimerSec <= 0.0f;
    if (StartsPushOff) {
        CharacterRun.JumpTakeoffTimerSec = Tuning.JumpTakeoffDelaySec;
    }
    if (CharacterRun.JumpTakeoffTimerSec > 0.0f) {
        constexpr f32 TickRoundingSec = 1e-4f;
        CharacterRun.JumpTakeoffTimerSec -= DeltaSec;
        if (CharacterRun.JumpTakeoffTimerSec <= TickRoundingSec) {
            CharacterRun.JumpTakeoffTimerSec = 0.0f;
            BufferJump = true;
        }
    }
    if (BufferJump) {
        CharacterRun.JumpBufferTimerSec = Tuning.JumpBufferTimeSec;
    } else {
        CharacterRun.JumpBufferTimerSec = std::max(0.0f, CharacterRun.JumpBufferTimerSec - DeltaSec);
    }
}

// Swaps to the crouching or standing capsule when the wish changed and the new shape fits.
void UpdateCrouchShape(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    bool WantsCrouch,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    if (WantsCrouch == CharacterRun.UsingCrouchShape) {
        return;
    }
    const JPH::Shape* DesiredShape = WantsCrouch ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
    if (Record.Character->SetShape(
            DesiredShape,
            0.02f,
            JPH::BroadPhaseLayerFilter{},
            ObjectFilter,
            BodyFilter,
            JPH::ShapeFilter{},
            *Sim.TempAllocator
        )) {
        Record.AppliedCrouchShape = WantsCrouch;
        CharacterRun.UsingCrouchShape = WantsCrouch;
        SyncCharacterPresence(Sim, Record, true);
    }
}

// Applies a root-motion turn to the character and returns the root-motion move as a horizontal velocity.
[[nodiscard]] core::Vec3 ApplyRootMotion(
    TrackedCharacterRecord& Record,
    const CharacterRootMotionRequest& Motion,
    f32 DeltaSec
) {
    if (std::abs(Motion.YawDeltaRad) > 1e-6f) {
        const core::Quat YawDelta = glm::angleAxis(Motion.YawDeltaRad, core::Vec3{0.0f, 1.0f, 0.0f});
        Record.LastRotation = SafeNormalizeQuat(YawDelta * Record.LastRotation);
        Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
    }
    return core::Vec3{Motion.WorldDeltaM.x / DeltaSec, 0.0f, Motion.WorldDeltaM.z / DeltaSec};
}

// Accelerates the velocity relative to the ground toward the desired one: traction-scaled ground limits on ground,
// air control in the air.
[[nodiscard]] core::Vec3 AccelerateRelativeHorizontal(
    const PhysicsWorld::ImplState& State,
    const CharacterControllerComponent& Tuning,
    const core::Quat& Rotation,
    const core::Vec3& RelativeHorizontal,
    const core::Vec3& DesiredHorizontalVelocity,
    std::optional<SurfaceType> GroundSurface,
    f32 ClampedMagnitude,
    f32 DeltaSec
) {
    core::GroundMoveLimits Limits{
        .AccelerationMps2 = Tuning.AirControlAccelerationMps2,
        .DecelerationMps2 = Tuning.AirControlAccelerationMps2,
    };
    if (GroundSurface.has_value()) {
        const f32 SurfaceTraction = std::clamp(State.Surfaces.Get(*GroundSurface).TractionScale, 0.15f, 1.5f);
        Limits = GroundMoveLimitsOf(Tuning);
        Limits.AccelerationMps2 *= SurfaceTraction;
        Limits.DecelerationMps2 *= SurfaceTraction;
    }
    const core::Vec3 Facing = SafeNormalizeQuat(Rotation) * core::Axis::Forward;
    const core::Vec2 Planar = core::StepGroundVelocity(
        core::Vec2{RelativeHorizontal.x, RelativeHorizontal.z},
        core::Vec2{DesiredHorizontalVelocity.x, DesiredHorizontalVelocity.z},
        glm::normalize(core::Vec2{Facing.x, Facing.z} + core::YawForwardXz(0.0f) * 1e-6f),
        ClampedMagnitude > 0.01f,
        Limits,
        DeltaSec
    );
    return core::Vec3{Planar.x, 0.0f, Planar.y};
}

// Turns the character toward the move direction at its turn speed, or following the animation's turn when it has one.
void TurnTowardMove(
    TrackedCharacterRecord& Record,
    const CharacterControllerComponent& Tuning,
    const core::Vec3& MoveDirection,
    std::optional<f32> AnimationTurnRad,
    f32 DeltaSec
) {
    const core::Quat Rotation = SafeNormalizeQuat(Record.LastRotation);
    const core::Vec3 LocalTarget = glm::inverse(Rotation) * MoveDirection;
    const f32 RemainingRad = core::YawOf(LocalTarget);
    const f32 OwnStepRad = core::FacingTurnStepRad(RemainingRad, glm::radians(Tuning.TurnSpeedDegPerSec), DeltaSec);
    const f32 StepRad = AnimationTurnRad.has_value()
        ? FacingStepFollowingAnimation(RemainingRad, OwnStepRad, *AnimationTurnRad, Tuning.TurnFollowsAnimationBlend)
        : OwnStepRad;
    Record.LastRotation = SafeNormalizeQuat(glm::angleAxis(StepRad, core::Vec3{0.0f, 1.0f, 0.0f}) * Rotation);
    Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
}

// Writes the solved velocity, blocked velocity, ground and movement state back to the runtime component.
void StoreCharacterStepResults(
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    bool PostGrounded,
    bool DidJump,
    const core::WorldPosition64& StartPosition,
    f32 DeltaSec
) {
    const core::Vec3 SolvedVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
    CharacterRun.VelocityMps = SolvedVelocity;
    CharacterRun.HorizontalSpeedMps =
        std::sqrt(SolvedVelocity.x * SolvedVelocity.x + SolvedVelocity.z * SolvedVelocity.z);
    if (DeltaSec > 0.0f) {
        constexpr f32 HalfLifeSec = 0.05f;
        core::Vec3 BlockedMps = SolvedVelocity - core::Vec3{Record.LastPosition.OffsetFrom(StartPosition)} / DeltaSec;
        BlockedMps.y = 0.0f;
        CharacterRun.BlockedVelocityMps =
            glm::mix(BlockedMps, CharacterRun.BlockedVelocityMps, std::exp2(-DeltaSec / HalfLifeSec));
    }
    CharacterRun.IsGrounded = PostGrounded;
    CharacterRun.GroundSurface =
        PostGrounded ? ExtractMaterialSurface(Record.Character->GetGroundMaterial()) : SurfaceType::Default;

    if (CharacterRun.State != CharacterMovementState::RecoveringFromRagdoll) {
        if (DidJump || (!PostGrounded && SolvedVelocity.y > 0.25f)) {
            CharacterRun.State = CharacterMovementState::Jumping;
        } else if (!PostGrounded) {
            CharacterRun.State = CharacterMovementState::Falling;
        } else if (CharacterRun.UsingCrouchShape) {
            CharacterRun.State = CharacterMovementState::Crouching;
        } else {
            CharacterRun.State = CharacterMovementState::Grounded;
        }
    }
    Record.CachedState = CharacterRun.State;
    Record.CachedGrounded = CharacterRun.IsGrounded;
}

// Whether ground lies at most StickToFloorStepDownM below the character's feet.
[[nodiscard]] bool HasGroundWithinStepDown(
    const JoltSimulationState& Sim,
    const TrackedCharacterRecord& Record,
    const CharacterControllerComponent& Tuning,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    constexpr f32 UpMarginM = 0.10f;  // Starts just above the feet, so ground at their height still counts.
    const JPH::RRayCast Ray(
        ToJoltRVec3(Record.LastPosition) + JPH::Vec3(0.0f, UpMarginM, 0.0f),
        JPH::Vec3(0.0f, -(UpMarginM + Tuning.StickToFloorStepDownM), 0.0f)
    );
    JPH::RayCastResult Hit{};
    return Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastRay(Ray, Hit, JPH::BroadPhaseLayerFilter{}, ObjectFilter, BodyFilter);
}

// One tick of a character the physics moves: input, jump and crouch, velocity, the Jolt move, facing and results.
void MoveCharacter(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld& TargetWorld,
    world::EntityId Entity,
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    const CharacterStepRequests& Requests,
    const MaskedObjectLayerFilter& ObjectFilter,
    bool IsRecoveringRagdoll,
    f32 DeltaSec
) {
    const CharacterControllerComponent& Tuning = Record.ActiveTuning;
    SyncCharacterPresence(Sim, Record, true);
    const QueryBodyExclusionFilter BodyFilter(
        PhysicsQueryFilter{.IgnoreSensors = true},
        Record.Character->GetInnerBodyID()
    );

    static const CharacterMoveInputComponent NoMoveInput{};
    const auto* AskedMoveInput = TargetWorld.TryGet<CharacterMoveInputComponent>(Record.Entity);
    const CharacterMoveInputComponent& MoveIntent = AskedMoveInput != nullptr ? *AskedMoveInput : NoMoveInput;
    const CharacterMoveDirection Move = ResolveMoveDirection(MoveIntent, IsRecoveringRagdoll);
    const core::Vec3& MoveDirection = Move.Direction;

    Record.Character->UpdateGroundVelocity();
    const bool OnSupportedGround = IsStandingOnGround(*Record.Character) &&
        !IsPerchedOnEdge(Sim, *Record.Character, Tuning, MoveDirection, ObjectFilter, BodyFilter);
    SurfaceType GroundSurf = SurfaceType::Default;
    if (OnSupportedGround) {
        GroundSurf = ExtractMaterialSurface(Record.Character->GetGroundMaterial());
        CharacterRun.CoyoteTimerSec = Tuning.CoyoteTimeSec;
    } else {
        CharacterRun.CoyoteTimerSec = std::max(0.0f, CharacterRun.CoyoteTimerSec - DeltaSec);
    }
    UpdateJumpTimers(
        CharacterRun,
        Tuning,
        Requests.Jumps.contains(Entity) && !IsRecoveringRagdoll,
        OnSupportedGround,
        DeltaSec
    );
    UpdateCrouchShape(Sim, Record, CharacterRun, MoveIntent.Crouch && OnSupportedGround, ObjectFilter, BodyFilter);

    const f32 TargetSpeed = std::max(0.0f, MoveIntent.MoveSpeedMps);
    const auto Turn = Requests.Turns.find(Entity);
    const std::optional<f32> AnimationTurnRad =
        Turn != Requests.Turns.end() ? std::optional<f32>{Turn->second} : std::nullopt;
    core::Vec3 DesiredHorizontalVelocity =
        (AnimationTurnRad.has_value()
             ? MoveDirectionFollowingFacing(MoveDirection, Record.LastRotation, Tuning.TurnFollowsAnimationBlend)
             : MoveDirection) *
        (TargetSpeed * Move.ClampedMagnitude);
    bool UsedRootMotionStep = false;
    if (const auto Motion = Requests.RootMotions.find(Entity);
        Motion != Requests.RootMotions.end() && DeltaSec > 1e-5f) {
        DesiredHorizontalVelocity = ApplyRootMotion(Record, Motion->second, DeltaSec);
        UsedRootMotionStep = true;
    }

    const core::Vec3 PreviousVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
    const core::Vec3 GroundVelocity =
        OnSupportedGround ? FromJoltVec3(Record.Character->GetGroundVelocity()) : core::Vec3{0.0f, 0.0f, 0.0f};
    core::Vec3 RelativeHorizontal{PreviousVelocity.x - GroundVelocity.x, 0.0f, PreviousVelocity.z - GroundVelocity.z};
    if (UsedRootMotionStep) {
        RelativeHorizontal = DesiredHorizontalVelocity;
    } else {
        RelativeHorizontal = AccelerateRelativeHorizontal(
            State,
            Tuning,
            Record.LastRotation,
            RelativeHorizontal,
            DesiredHorizontalVelocity,
            OnSupportedGround ? std::optional<SurfaceType>{GroundSurf} : std::nullopt,
            Move.ClampedMagnitude,
            DeltaSec
        );
    }

    const core::Vec3 EffectiveGravity = State.Config.Gravity * Tuning.GravityScale;
    f32 NextVerticalVelocity = OnSupportedGround ? GroundVelocity.y : PreviousVelocity.y;
    bool DidJump = false;
    if (CharacterRun.JumpBufferTimerSec > 0.0f && CharacterRun.CoyoteTimerSec > 0.0f &&
        !CharacterRun.UsingCrouchShape) {
        NextVerticalVelocity = GroundVelocity.y + Tuning.JumpVelocityMps;
        CharacterRun.JumpBufferTimerSec = 0.0f;
        CharacterRun.CoyoteTimerSec = 0.0f;
        DidJump = true;
    } else if (!OnSupportedGround || glm::length(RelativeHorizontal) > 1e-3f) {
        NextVerticalVelocity += EffectiveGravity.y * DeltaSec;
    }

    JPH::Vec3 CombinedVelocity = ToJoltVec3(
        core::Vec3{
            GroundVelocity.x + RelativeHorizontal.x,
            NextVerticalVelocity,
            GroundVelocity.z + RelativeHorizontal.z
        }
    );
    if (Record.Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnSteepGround) {
        CombinedVelocity = Record.Character->CancelVelocityTowardsSteepSlopes(CombinedVelocity);
    }
    Record.Character->SetLinearVelocity(CombinedVelocity);

    JPH::CharacterVirtual::ExtendedUpdateSettings ExtendedSettings{};
    ExtendedSettings.mStickToFloorStepDown =
        DidJump ? JPH::Vec3::sZero() : JPH::Vec3(0.0f, -Tuning.StickToFloorStepDownM, 0.0f);
    ExtendedSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, Tuning.MaxStepHeightM, 0.0f);
    const core::WorldPosition64 StartPosition = FromJoltRVec3(Record.Character->GetPosition());
    Record.Character->ExtendedUpdate(
        DeltaSec,
        ToJoltVec3(EffectiveGravity),
        ExtendedSettings,
        JPH::BroadPhaseLayerFilter{},
        ObjectFilter,
        BodyFilter,
        JPH::ShapeFilter{},
        *Sim.TempAllocator
    );

    if (Move.ClampedMagnitude > 0.05f) {
        TurnTowardMove(Record, Tuning, MoveDirection, AnimationTurnRad, DeltaSec);
    }
    Record.LastPosition = FromJoltRVec3(Record.Character->GetPosition());
    const bool PostGrounded = IsStandingOnGround(*Record.Character) &&
        !IsPerchedOnEdge(Sim, *Record.Character, Tuning, MoveDirection, ObjectFilter, BodyFilter);
    StoreCharacterStepResults(Record, CharacterRun, PostGrounded, DidJump, StartPosition, DeltaSec);
    CharacterRun.SteppingDown = !PostGrounded && CharacterRun.CoyoteTimerSec > 0.0f &&
        HasGroundWithinStepDown(Sim, Record, Tuning, ObjectFilter, BodyFilter);
}

}  // namespace

void StepCharacters(
    PhysicsWorld& /*Physics*/,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld TargetWorld,
    f32 DeltaSec
) {
    const CharacterStepRequests Requests = TakeCharacterStepRequests(TargetWorld);
    if (Sim.CharactersByEntity.empty() || DeltaSec <= 0.0f) {
        return;
    }

    const u32 CharacterCollideMask = (1u << CompiledPhysicsLayers::DefaultIndex);
    const MaskedObjectLayerFilter ObjectFilter(CharacterCollideMask);

    for (const auto& [Entity, RecordPtr] : Sim.CharactersByEntity) {
        TrackedCharacterRecord& Record = *RecordPtr;
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Record.Entity);
        if (Character == nullptr || CharacterRun == nullptr || !Character->Enabled || Record.Character == nullptr) {
            continue;
        }

        // An active Jolt ragdoll owns the entity's collision and transform; keep the CharacterVirtual dormant.
        if (CharacterRun->State == CharacterMovementState::Ragdoll) {
            ParkCharacter(TargetWorld, Sim, Record, *CharacterRun, /*StopMotion=*/false);
            continue;
        }
        // Stays set for the whole tick, also when the recovery ends now.
        const bool IsRecoveringRagdoll = (CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll);
        if (IsRecoveringRagdoll) {
            AdvanceRagdollRecovery(TargetWorld, Record.Entity, *CharacterRun, DeltaSec);
        }
        if (TargetWorld.Has<CharacterExternalControlComponent>(Record.Entity)) {
            CharacterRun->State = CharacterMovementState::ExternalControl;
            ParkCharacter(TargetWorld, Sim, Record, *CharacterRun, /*StopMotion=*/true);
            continue;
        }
        if (CharacterRun->State == CharacterMovementState::ExternalControl) {
            CharacterRun->State = CharacterMovementState::Grounded;
            CharacterRun->StateTimerSec = 0.0f;
            SnapCharacterToTransform(TargetWorld, Record, /*StopMotion=*/true);
        }
        MoveCharacter(
            State,
            Sim,
            TargetWorld,
            Entity,
            Record,
            *CharacterRun,
            Requests,
            ObjectFilter,
            IsRecoveringRagdoll,
            DeltaSec
        );
    }
}

void SyncCharactersToWorld(JoltSimulationState& Sim, CharacterResultWorld TargetWorld) {
    if (Sim.CharactersByEntity.empty()) {
        return;
    }

    for (const auto& [Entity, RecordPtr] : Sim.CharactersByEntity) {
        TrackedCharacterRecord& Record = *RecordPtr;
        if (!TargetWorld.IsAlive(Record.Entity)) {
            continue;
        }
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        const auto* CharacterRun = TargetWorld.TryGet<CharacterControllerRuntimeComponent>(Record.Entity);
        if (Character != nullptr && CharacterRun != nullptr) {
            if (CharacterRun->State == CharacterMovementState::Ragdoll ||
                CharacterRun->State == CharacterMovementState::ExternalControl ||
                TargetWorld.Has<CharacterExternalControlComponent>(Record.Entity)) {
                continue;
            }
        }
        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            Transform->Position = Record.LastPosition;
            Transform->Rotation = Record.LastRotation;
        }
        if (auto BodyIt = Sim.BodiesByEntity.find(Entity); BodyIt != Sim.BodiesByEntity.end()) {
            BodyIt->second.LastPosition = Record.LastPosition;
            BodyIt->second.LastRotation = Record.LastRotation;
        }
    }
}

void EmitCharacterDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders && !Settings.DrawVelocities) {
        return;
    }
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    for (const auto& [Entity, RecordPtr] : Sim.CharactersByEntity) {
        const TrackedCharacterRecord& Record = *RecordPtr;
        if (Record.LastPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
            continue;
        }
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        const auto* CharacterRun = TargetWorld.TryGet<CharacterControllerRuntimeComponent>(Record.Entity);
        if (Character == nullptr || CharacterRun == nullptr ||
            TargetWorld.Has<CharacterExternalControlComponent>(Record.Entity) ||
            CharacterRun->State == CharacterMovementState::ExternalControl ||
            CharacterRun->State == CharacterMovementState::Ragdoll) {
            continue;
        }
        const f32 Rad = Record.ActiveTuning.CapsuleRadiusM;
        const f32 HalfH = Record.AppliedCrouchShape ? Record.ActiveTuning.CrouchCapsuleHalfHeightM
                                                    : Record.ActiveTuning.StandingCapsuleHalfHeightM;
        const core::WorldPosition64 Center = Record.LastPosition.Translated(core::Vec3{0.0f, Rad + HalfH, 0.0f});

        if (Settings.DrawColliders) {
            const core::Vec4 Color =
                CharacterRun->IsGrounded ? core::Vec4{0.30f, 1.0f, 0.55f, 1.0f} : core::Vec4{1.0f, 0.65f, 0.20f, 1.0f};
            OutDebugDraw.AddWireCapsule(Center, Rad, HalfH, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color);
        }
        if (Settings.DrawVelocities && glm::dot(CharacterRun->VelocityMps, CharacterRun->VelocityMps) > 0.01f) {
            OutDebugDraw.AddLine(
                Center,
                Center.Translated(CharacterRun->VelocityMps * 0.25f),
                core::Vec4{1.0f, 0.40f, 0.15f, 1.0f},
                true,
                1
            );
        }
    }
}

core::Json InspectCharacters(const JoltSimulationState& Sim, const world::World* OptionalWorld) {
    core::Json Array = core::Json::MakeArray();
    for (const auto& [Entity, RecordPtr] : Sim.CharactersByEntity) {
        const TrackedCharacterRecord& Record = *RecordPtr;
        std::string_view StateString = core::EnumName(Record.CachedState);
        bool Grounded = Record.CachedGrounded;
        if (OptionalWorld != nullptr) {
            if (const auto* CharacterRun = OptionalWorld->TryGet<CharacterControllerRuntimeComponent>(Record.Entity)) {
                StateString = core::EnumName(CharacterRun->State);
                Grounded = CharacterRun->IsGrounded;
            }
        }
        Array.PushBack({
            {"entity_index", Record.Entity.Index},
            {"state", StateString},
            {"grounded", Grounded},
        });
    }
    return Array;
}

void SetTrackedCharacterPresence(JoltSimulationState& Sim, world::EntityId Entity, bool ActiveInWorld) {
    if (!Entity.IsValid()) {
        return;
    }
    const auto Found = Sim.CharactersByEntity.find(Entity);
    if (Found != Sim.CharactersByEntity.end() && Found->second != nullptr) {
        SyncCharacterPresence(Sim, *Found->second, ActiveInWorld);
    }
}

void TeleportTrackedCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
) {
    if (!Entity.IsValid()) {
        return;
    }
    const core::Quat SafeRotation = SafeNormalizeQuat(Rotation);
    const auto Found = Sim.CharactersByEntity.find(Entity);
    if (Found != Sim.CharactersByEntity.end() && Found->second != nullptr) {
        TrackedCharacterRecord& Record = *Found->second;
        Record.LastPosition = Position;
        Record.LastRotation = SafeRotation;
        if (Record.Character != nullptr) {
            Record.Character->SetPosition(ToJoltRVec3(Position));
            Record.Character->SetRotation(ToJoltQuat(SafeRotation));
            Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
        }
    }
    if (auto BodyIt = Sim.BodiesByEntity.find(Entity); BodyIt != Sim.BodiesByEntity.end()) {
        BodyIt->second.LastPosition = Position;
        BodyIt->second.LastRotation = SafeRotation;
    }
}

}  // namespace plana::physics
