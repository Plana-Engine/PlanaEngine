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

core::GroundMoveLimits GroundMoveLimitsOf(
    const CharacterControllerComponent& Character,
    const CharacterMoveInputComponent& MoveInput
) {
    const f32 Response = MoveInput.FacingYawRad.has_value() ? Character.FacingResponseScale : 1.0f;
    return core::GroundMoveLimits{
        .AccelerationMps2 = Character.GroundAccelerationMps2 * Response,
        .FullSpeedSec = Character.GroundFullSpeedSec / Response,
        .DecelerationMps2 = Character.GroundDecelerationMps2 * Response,
        .TurnRateRadPerSec = glm::radians(Character.TurnSpeedDegPerSec),
        .TurnFrictionPerSec = Character.GroundTurnFrictionPerSec,
        // A character asked to face elsewhere never faces its move, so waiting for that would hold it in place.
        .FaceBeforeAccelerating = Character.FaceBeforeAccelerating && !MoveInput.FacingYawRad.has_value(),
    };
}

namespace {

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

// What the other machines need to show the character as its own machine moves it.
constexpr core::Replicated OwnerDecides{.DecidedBy = core::FieldDecider::Owner, .Precision = 0.01};

const core::TypeDescriptor& CharacterControllerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerComponent>(
            "Capsule character movement (Jolt CharacterVirtual): wall sliding, steps, slope limit"
        )
            .Requires<world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &CharacterControllerComponent::Enabled)
            .Field("CapsuleRadiusM", &CharacterControllerComponent::CapsuleRadiusM)
            .Range(0.08, 2.0)
            .Step(0.01)
            .Field("StandingCylinderHalfHeightM", &CharacterControllerComponent::StandingCylinderHalfHeightM)
            .Range(0.1, 3.0)
            .Step(0.01)
            .Field("CrouchCylinderHalfHeightM", &CharacterControllerComponent::CrouchCylinderHalfHeightM)
            .Range(0.05, 3.0)
            .Step(0.01)
            .Field("CharacterMassKg", &CharacterControllerComponent::CharacterMassKg)
            .AtLeast(5.0)
            .Step(1.0)
            .Field("MaxPushStrengthN", &CharacterControllerComponent::MaxPushStrengthN)
            .AtLeast(10.0)
            .Step(10.0)
            .Field("CollidesWithCharacters", &CharacterControllerComponent::CollidesWithCharacters)
            .Describe("False lets other characters walk through it, for crowds that must pass a narrow way")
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
            .Field("GroundFullSpeedSec", &CharacterControllerComponent::GroundFullSpeedSec)
            .AtLeast(0.0)
            .Step(0.05)
            .Describe("Above 0: seconds to reach the asked speed, slow or fast; replaces GroundAccelerationMps2")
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
            .Field("FacingResponseScale", &CharacterControllerComponent::FacingResponseScale)
            .Range(0.1, 10.0)
            .Step(0.1)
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
            .Describe(
                "Height the capsule is lifted to get over a step; its round foot climbs about 0.1 m more, so a step "
                "that must block has to be higher than that"
            )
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
            "Where the game or an AI asks a character to move this tick (physics reads it; none: it stands still)"
        )
            .Requires<CharacterControllerComponent>()
            .Field("MoveInput", &CharacterMoveInputComponent::MoveInput, OwnerDecides)
            .Transient()
            .Field("ReferenceYawRad", &CharacterMoveInputComponent::ReferenceYawRad, OwnerDecides)
            .Transient()
            .Field("FacingYawRad", &CharacterMoveInputComponent::FacingYawRad)
            .Transient()
            .Field("MoveSpeedMps", &CharacterMoveInputComponent::MoveSpeedMps)
            .Transient()
            .AtLeast(0.0)
            .Step(0.05)
            .Field("Crouch", &CharacterMoveInputComponent::Crouch, OwnerDecides)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterExternalControlComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterExternalControlComponent>(
            "While present, physics leaves the character alone and other gameplay logic moves its Transform"
        )
            .Requires<CharacterControllerComponent>()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterControllerRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerRuntimeComponent>(
            "Character movement physics produced (runtime only, added by physics): state, velocity, ground, timers"
        )
            .Field("State", &CharacterControllerRuntimeComponent::State, OwnerDecides)
            .Field("VelocityMps", &CharacterControllerRuntimeComponent::VelocityMps, OwnerDecides)
            .Field("GroundVelocityMps", &CharacterControllerRuntimeComponent::GroundVelocityMps, OwnerDecides)
            .Describe("Velocity of the ground that carries it, a lift or a moving platform")
            .Field("SpeedOverGroundMps", &CharacterControllerRuntimeComponent::SpeedOverGroundMps, OwnerDecides)
            .Describe("Speed over the ground it stands on")
            .Field("IsGrounded", &CharacterControllerRuntimeComponent::IsGrounded, OwnerDecides)
            .Field("GroundSurface", &CharacterControllerRuntimeComponent::GroundSurface)
            .Field("CoyoteRemainingSec", &CharacterControllerRuntimeComponent::CoyoteRemainingSec)
            .Field("JumpBufferRemainingSec", &CharacterControllerRuntimeComponent::JumpBufferRemainingSec)
            .Field("JumpTakeoffRemainingSec", &CharacterControllerRuntimeComponent::JumpTakeoffRemainingSec)
            .Field("UsingCrouchShape", &CharacterControllerRuntimeComponent::UsingCrouchShape, OwnerDecides)
            .Field("IsLaunched", &CharacterControllerRuntimeComponent::IsLaunched)
            .Describe("Flies from a CharacterLaunchRequest and has not landed yet; root motion does not move it")
            .Field("BlockedVelocityMps", &CharacterControllerRuntimeComponent::BlockedVelocityMps, OwnerDecides)
            .Build();
    return Descriptor;
}

namespace {

[[nodiscard]] bool IsStandingOnGround(const JPH::CharacterVirtual& Character) {
    constexpr f32 MaxSeparationSpeedMps = 0.1f;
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
    const f32 OffRad = core::YawRadOf(LocalInput);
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

[[nodiscard]] bool IsPerchedOnEdge(
    const JoltSimulationState& Sim,
    const JPH::CharacterVirtual& Character,
    const CharacterControllerComponent& Controller,
    const core::Vec3& MoveDirection,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    if (Character.GetGroundState() != JPH::CharacterBase::EGroundState::OnGround) {
        return false;
    }
    const JPH::Vec3 ToContact = JPH::Vec3(Character.GetGroundPosition() - Character.GetPosition());
    const core::Vec3 HorizontalToContact{ToContact.GetX(), 0.0f, ToContact.GetZ()};
    if (glm::length(HorizontalToContact) <= Controller.PerchRadiusM ||
        glm::dot(MoveDirection, HorizontalToContact) > 0.0f) {
        return false;
    }
    constexpr f32 GapMarginM = 0.05f;
    const f32 RadiusM = Controller.CapsuleRadiusM;
    const f32 MaxGroundGapM = RadiusM * (1.0f / std::cos(MaxSlopeAngleRad(Controller)) - 1.0f) + GapMarginM;
    const JPH::RRayCast Ray(
        Character.GetPosition() + JPH::Vec3(0.0f, RadiusM, 0.0f),
        JPH::Vec3(0.0f, -(RadiusM + MaxGroundGapM), 0.0f)
    );
    JPH::RayCastResult Hit{};
    return !Sim.JoltSystem.GetNarrowPhaseQuery()
                .CastRay(Ray, Hit, JPH::BroadPhaseLayerFilter{}, ObjectFilter, BodyFilter);
}

void SyncCharacterPresence(JoltSimulationState& Sim, TrackedCharacterRecord& Record, bool ActiveInWorld) {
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

    const bool MeetsCharacters = Record.AppliedController.CollidesWithCharacters;
    if (MeetsCharacters != Record.RegisteredInVsCharacter) {
        if (MeetsCharacters) {
            Sim.CharacterVsCharacter.Add(Record.Character.GetPtr());
        } else {
            Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
        }
        Record.RegisteredInVsCharacter = MeetsCharacters;
    }
    Record.Character->SetCharacterVsCharacterCollision(MeetsCharacters ? &Sim.CharacterVsCharacter : nullptr);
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
    if (Record.RegisteredInVsCharacter) {
        Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
    }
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
    Sim.Carried.NextCharacterId = 1u;
}

namespace {

// A ragdoll or another system can move the entity instead; the character then has no collision of its own.
template <typename WorldT>
[[nodiscard]] bool ControllerMovesEntity(
    const WorldT& TargetWorld,
    world::EntityId Entity,
    const CharacterControllerRuntimeComponent& CharacterRun
) {
    return CharacterRun.State != CharacterMovementState::ExternalControl &&
        CharacterRun.State != CharacterMovementState::Ragdoll &&
        !TargetWorld.template Has<CharacterExternalControlComponent>(Entity);
}

void DestroyStaleCharacters(JoltSimulationState& Sim, const CharacterSourceWorld& TargetWorld) {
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
}

void DestroyColliderBody(JoltSimulationState& Sim, world::EntityId Entity) {
    const auto Found = Sim.BodiesByEntity.find(Entity);
    if (Found == Sim.BodiesByEntity.end()) {
        return;
    }
    if (Found->second.Owner == BodyOwnerKind::StandaloneCollider) {
        RemoveBody(Sim, Found->second);
    }
    Sim.BodiesByEntity.erase(Found);
}

void StoreController(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    const CharacterControllerComponent& Character
) {
    Record.AppliedController = Character;
    Record.StandingShape =
        BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.StandingCylinderHalfHeightM);
    Record.CrouchingShape =
        BuildFootAnchoredCapsule(Sim, Character.CapsuleRadiusM, Character.CrouchCylinderHalfHeightM);
}

[[nodiscard]] JPH::Ref<JPH::CharacterVirtual> MakeJoltCharacter(
    JoltSimulationState& Sim,
    const TrackedCharacterRecord& Record,
    JPH::CharacterID Id,
    JPH::BodyID InnerBodyId,
    bool Collides
) {
    const CharacterControllerComponent& Character = Record.AppliedController;
    const JPH::RefConst<JPH::Shape> Shape = Record.AppliedCrouchShape ? Record.CrouchingShape : Record.StandingShape;
    JPH::CharacterVirtualSettings Settings;
    Settings.mID = Id;
    Settings.mShape = Shape;
    Settings.mInnerBodyShape = Collides ? Shape : Sim.EmptyCharacterShape;
    Settings.mInnerBodyIDOverride = InnerBodyId;
    Settings.mInnerBodyLayer = EncodeObjectLayer(CompiledPhysicsLayers::CharacterIndex, BroadPhaseLayers::Moving);
    Settings.mMass = Character.CharacterMassKg;
    Settings.mMaxStrength = Character.MaxPushStrengthN;
    Settings.mMaxSlopeAngle = MaxSlopeAngleRad(Character);
    Settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -Character.CapsuleRadiusM);
    Settings.mEnhancedInternalEdgeRemoval = true;
    JPH::Ref<JPH::CharacterVirtual> Made = new JPH::CharacterVirtual(
        &Settings,
        ToJoltRVec3(Record.LastPosition),
        ToJoltQuat(Record.LastRotation),
        Record.Entity.Pack64(),
        &Sim.JoltSystem
    );
    Made->SetListener(&Sim.CharacterPushListener);
    Made->SetCharacterVsCharacterCollision(&Sim.CharacterVsCharacter);
    return Made;
}

void TrackInnerBody(JoltSimulationState& Sim, const TrackedCharacterRecord& Record) {
    const JPH::BodyID InnerId = Record.Character->GetInnerBodyID();
    if (InnerId.IsInvalid()) {
        return;
    }
    Sim.JoltSystem.GetBodyInterface().SetUserData(InnerId, Record.Entity.Pack64());
    {
        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), InnerId);
        if (Lock.Succeeded()) {
            Lock.GetBody().SetAllowSleeping(false);
        }
    }
    Sim.BodiesByEntity[Record.Entity] = TrackedBodyRecord{
        .Entity = Record.Entity,
        .BodyId = InnerId,
        .Layer = CharacterPhysicsLayer,
        .LayerIndex = CompiledPhysicsLayers::CharacterIndex,
        .Owner = BodyOwnerKind::CharacterInner,
        .LastCollider = {.Surface = SurfaceType::Character},
        .LastSettings = {.Body = {.MotionKind = BodyMotionKind::Kinematic}},
        .LastPosition = Record.LastPosition,
        .LastRotation = Record.LastRotation,
    };
}

}  // namespace

bool RecreateTrackedCharacter(
    JoltSimulationState& Sim,
    const TrackedCharacterRecord& Saved,
    JPH::CharacterID Id,
    JPH::BodyID InnerBodyId
) {
    auto Record = std::make_unique<TrackedCharacterRecord>(Saved);
    Record->Character = MakeJoltCharacter(Sim, *Record, Id, InnerBodyId, true);
    if (Record->Character->GetInnerBodyID() != InnerBodyId) {
        return false;
    }
    TrackInnerBody(Sim, *Record);
    Sim.CharactersByEntity.insert_or_assign(Saved.Entity, std::move(Record));
    return true;
}

namespace {

void StartTrackingCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const CharacterControllerComponent& Character,
    const CharacterControllerRuntimeComponent& CharacterRun,
    bool Collides
) {
    DestroyColliderBody(Sim, Entity);
    auto Record = std::make_unique<TrackedCharacterRecord>();
    Record->Entity = Entity;
    StoreController(Sim, *Record, Character);
    Record->LastPosition = Transform.Position;
    Record->LastRotation = SafeNormalizeQuat(Transform.Rotation);
    Record->AppliedCrouchShape = CharacterRun.UsingCrouchShape;
    Record->Character =
        MakeJoltCharacter(Sim, *Record, JPH::CharacterID(Sim.Carried.NextCharacterId++), JPH::BodyID{}, Collides);
    if (Collides) {
        Record->Character->SetLinearVelocity(ToJoltVec3(CharacterRun.VelocityMps));
    }
    TrackInnerBody(Sim, *Record);
    SyncCharacterPresence(Sim, *Record, Collides);
    Sim.CharactersByEntity.emplace(Entity, std::move(Record));
}

void ApplyChangedController(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    const CharacterControllerComponent& Character,
    bool Collides
) {
    StoreController(Sim, Record, Character);
    Record.Character->SetMass(Character.CharacterMassKg);
    Record.Character->SetMaxStrength(Character.MaxPushStrengthN);
    Record.Character->SetMaxSlopeAngle(MaxSlopeAngleRad(Character));
    Record.Character->SetSupportingVolume(JPH::Plane(JPH::Vec3::sAxisY(), -Character.CapsuleRadiusM));
    Record.Character->SetShape(
        Record.AppliedCrouchShape ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr(),
        FLT_MAX,
        JPH::BroadPhaseLayerFilter{},
        MaskedObjectLayerFilter(1u << CompiledPhysicsLayers::DefaultIndex),
        QueryBodyExclusionFilter(
            Sim.Synced,
            PhysicsQueryFilter{.IgnoreSensors = true},
            Record.Character->GetInnerBodyID()
        ),
        JPH::ShapeFilter{},
        *Sim.TempAllocator
    );
    SyncCharacterPresence(Sim, Record, Collides);
}

}  // namespace

void SyncCharactersFromWorld(JoltSimulationState& Sim, CharacterSourceWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncCharactersFromWorld");
    DestroyStaleCharacters(Sim, TargetWorld);
    TargetWorld.Each<world::TransformComponent, CharacterControllerComponent, CharacterControllerRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const CharacterControllerComponent& Character,
            const CharacterControllerRuntimeComponent& CharacterRun) {
            if (!Character.Enabled) {
                return;
            }
            const bool Collides = ControllerMovesEntity(TargetWorld, Entity, CharacterRun);
            const auto Found = Sim.CharactersByEntity.find(Entity);
            if (Found == Sim.CharactersByEntity.end()) {
                StartTrackingCharacter(Sim, Entity, Transform, Character, CharacterRun, Collides);
                return;
            }
            TrackedCharacterRecord& Record = *Found->second;
            if (Record.AppliedController != Character) {
                ApplyChangedController(Sim, Record, Character, Collides);
            }
        }
    );
}

namespace {

struct CharacterStepRequests {
    std::set<world::EntityId> Jumps;
    std::map<world::EntityId, CharacterLaunchRequest> Launches;
    std::map<world::EntityId, CharacterRootMotionRequest> RootMotions;
    std::map<world::EntityId, f32> Turns;
};

[[nodiscard]] CharacterStepRequests TakeCharacterStepRequests(CharacterStepWorld& TargetWorld) {
    CharacterStepRequests Requests;
    for (const CharacterJumpRequest& Jump : TargetWorld.TakeRequests<CharacterJumpRequest>()) {
        Requests.Jumps.insert(TargetWorld.Resolve(Jump.Target));
    }
    for (const CharacterLaunchRequest& Launch : TargetWorld.TakeRequests<CharacterLaunchRequest>()) {
        Requests.Launches.insert_or_assign(TargetWorld.Resolve(Launch.Target), Launch);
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

enum class SnapVelocity { Preserve, Clear };

void SnapCharacterToTransform(CharacterStepWorld& TargetWorld, TrackedCharacterRecord& Record, SnapVelocity Velocity) {
    if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
        Record.LastPosition = Transform->Position;
        Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
        Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
        Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
        if (Velocity == SnapVelocity::Clear) {
            Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
        }
    }
}

void ParkCharacter(
    CharacterStepWorld& TargetWorld,
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    SnapVelocity Velocity
) {
    // Only what is named here outlives the parking: timers, contacts and blocked velocity belong to the walk it left.
    CharacterRun = CharacterControllerRuntimeComponent{
        .State = CharacterRun.State,
        .VelocityMps = Velocity == SnapVelocity::Clear ? core::Vec3{0.0f} : CharacterRun.VelocityMps,
        .GroundTravelM = CharacterRun.GroundTravelM,
        .UsingCrouchShape = CharacterRun.UsingCrouchShape,
    };
    SyncCharacterPresence(Sim, Record, false);
    SnapCharacterToTransform(TargetWorld, Record, Velocity);
}

// The ragdoll decides how long getting up takes; a character whose ragdoll is done or gone stands on its own again.
void EndRecoveryWithRagdoll(
    const CharacterStepWorld& TargetWorld,
    world::EntityId Entity,
    CharacterControllerRuntimeComponent& CharacterRun
) {
    if (CharacterRun.State != CharacterMovementState::RecoveringFromRagdoll) {
        return;
    }
    const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
    if (RagdollRun == nullptr || !RagdollRun->IsRecovering()) {
        CharacterRun.State = CharacterMovementState::Grounded;
    }
}

struct CharacterMoveDirection {
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    f32 ClampedMagnitude = 0.0f;
};

[[nodiscard]] CharacterMoveDirection ResolveMoveDirection(
    const CharacterMoveInputComponent& MoveIntent,
    bool IsRecoveringRagdoll
) {
    CharacterMoveDirection Move;
    Move.Direction = IsRecoveringRagdoll ? core::Vec3{0.0f} : MoveIntent.WorldMoveInput();
    const f32 InputMagnitude = glm::length(Move.Direction);
    Move.ClampedMagnitude = std::clamp(InputMagnitude, 0.0f, 1.0f);
    if (InputMagnitude > 1e-4f) {
        Move.Direction /= InputMagnitude;
    } else {
        Move.Direction = core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return Move;
}

[[nodiscard]] bool UpdateJumpTimers(
    CharacterControllerRuntimeComponent& CharacterRun,
    const CharacterControllerComponent& Controller,
    bool Pressed,
    bool OnSupportedGround,
    f32 DeltaSec
) {
    const bool StartsPushOff = Pressed && OnSupportedGround && Controller.JumpTakeoffDelaySec > 0.0f &&
        CharacterRun.JumpTakeoffRemainingSec <= 0.0f;
    bool BufferJump = Pressed && !StartsPushOff && CharacterRun.JumpTakeoffRemainingSec <= 0.0f;
    if (StartsPushOff) {
        CharacterRun.JumpTakeoffRemainingSec = Controller.JumpTakeoffDelaySec;
    }
    if (CharacterRun.JumpTakeoffRemainingSec > 0.0f) {
        constexpr f32 TickRoundingSec = 1e-4f;
        CharacterRun.JumpTakeoffRemainingSec -= DeltaSec;
        if (CharacterRun.JumpTakeoffRemainingSec <= TickRoundingSec) {
            CharacterRun.JumpTakeoffRemainingSec = 0.0f;
            BufferJump = true;
        }
    }
    if (BufferJump) {
        CharacterRun.JumpBufferRemainingSec = Controller.JumpBufferTimeSec;
    } else {
        CharacterRun.JumpBufferRemainingSec = std::max(0.0f, CharacterRun.JumpBufferRemainingSec - DeltaSec);
    }
    return BufferJump || CharacterRun.JumpBufferRemainingSec > 0.0f;
}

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

void TurnByRootMotion(TrackedCharacterRecord& Record, f32 YawDeltaRad) {
    if (std::abs(YawDeltaRad) > 1e-6f) {
        const core::Quat YawDelta = glm::angleAxis(YawDeltaRad, core::Axis::Up);
        Record.LastRotation = SafeNormalizeQuat(YawDelta * Record.LastRotation);
        Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
    }
}

[[nodiscard]] core::Vec3 AccelerateRelativeHorizontal(
    const PhysicsWorld::ImplState& State,
    const CharacterControllerComponent& Controller,
    const CharacterMoveInputComponent& MoveIntent,
    const core::Quat& Rotation,
    const core::Vec3& RelativeHorizontal,
    const core::Vec3& DesiredHorizontalVelocity,
    std::optional<SurfaceType> GroundSurface,
    f32 ClampedMagnitude,
    f32 DeltaSec
) {
    core::GroundMoveLimits Limits{
        .AccelerationMps2 = Controller.AirControlAccelerationMps2,
        .DecelerationMps2 = Controller.AirControlAccelerationMps2,
    };
    if (GroundSurface.has_value()) {
        const f32 SurfaceTraction = std::clamp(State.Surfaces.Get(*GroundSurface).TractionScale, 0.15f, 1.5f);
        Limits = GroundMoveLimitsOf(Controller, MoveIntent);
        Limits.AccelerationMps2 *= SurfaceTraction;
        Limits.DecelerationMps2 *= SurfaceTraction;
        Limits.FullSpeedSec /= std::max(SurfaceTraction, 1e-3f);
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

// The direction the character turns toward this tick, or nothing when it keeps its facing.
[[nodiscard]] std::optional<core::Vec3> FindWantedFacing(
    const CharacterMoveInputComponent& MoveIntent,
    const CharacterMoveDirection& Move,
    bool IsRecoveringRagdoll
) {
    if (IsRecoveringRagdoll) {
        return std::nullopt;
    }
    if (MoveIntent.FacingYawRad.has_value()) {
        return core::YawForward(MoveIntent.FacingYawRad->Value);
    }
    return Move.ClampedMagnitude > 0.05f ? std::optional{Move.Direction} : std::nullopt;
}

void TurnToward(
    TrackedCharacterRecord& Record,
    const CharacterControllerComponent& Controller,
    const core::Vec3& WantedFacing,
    std::optional<f32> AnimationTurnRad,
    f32 DeltaSec
) {
    const core::Quat Rotation = SafeNormalizeQuat(Record.LastRotation);
    const core::Vec3 LocalTarget = glm::inverse(Rotation) * WantedFacing;
    const f32 RemainingRad = core::YawRadOf(LocalTarget);
    const f32 OwnStepRad = core::FacingTurnStepRad(RemainingRad, glm::radians(Controller.TurnSpeedDegPerSec), DeltaSec);
    const f32 StepRad = AnimationTurnRad.has_value() ? FacingStepFollowingAnimation(
                                                           RemainingRad,
                                                           OwnStepRad,
                                                           *AnimationTurnRad,
                                                           Controller.TurnFollowsAnimationBlend
                                                       )
                                                     : OwnStepRad;
    Record.LastRotation = SafeNormalizeQuat(glm::angleAxis(StepRad, core::Axis::Up) * Rotation);
    Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
}

// Jolt keeps the velocity a character asked for even when a ceiling stopped it.
void StopRiseAtCeiling(TrackedCharacterRecord& Record, const core::WorldPosition64& StartPosition, f32 DeltaSec) {
    const JPH::Vec3 Velocity = Record.Character->GetLinearVelocity();
    const f32 RiseMps = static_cast<f32>(Record.LastPosition.OffsetFrom(StartPosition).y) / DeltaSec;
    if (Velocity.GetY() > 0.0f && RiseMps < Velocity.GetY()) {
        Record.Character->SetLinearVelocity(JPH::Vec3(Velocity.GetX(), std::max(RiseMps, 0.0f), Velocity.GetZ()));
    }
}

[[nodiscard]] bool HasGroundWithinStepDown(
    const JoltSimulationState& Sim,
    const TrackedCharacterRecord& Record,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    constexpr f32 UpMarginM = 0.10f;
    const JPH::RRayCast Ray(
        Record.Character->GetPosition() + JPH::Vec3(0.0f, UpMarginM, 0.0f),
        JPH::Vec3(0.0f, -(UpMarginM + Record.AppliedController.StickToFloorStepDownM), 0.0f)
    );
    JPH::RayCastResult Hit{};
    return Sim.JoltSystem.GetNarrowPhaseQuery()
        .CastRay(Ray, Hit, JPH::BroadPhaseLayerFilter{}, ObjectFilter, BodyFilter);
}

struct CharacterSupport {
    SurfaceType Surface = SurfaceType::Default;
    bool Touching = false;  // false on the way down to the next stair
};

// What holds the character up, or nothing in a fall, a jump or on the edge of a drop. A character that had support
// keeps it while the ground is no further below than a step down, so a flight of stairs is one ground.
[[nodiscard]] std::optional<CharacterSupport> FindSupport(
    const JoltSimulationState& Sim,
    const TrackedCharacterRecord& Record,
    const std::optional<SurfaceType>& SurfaceBefore,
    const core::Vec3& MoveDirection,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter
) {
    const JPH::CharacterVirtual& Character = *Record.Character;
    if (IsStandingOnGround(Character) &&
        !IsPerchedOnEdge(Sim, Character, Record.AppliedController, MoveDirection, ObjectFilter, BodyFilter)) {
        return CharacterSupport{.Surface = ExtractMaterialSurface(Character.GetGroundMaterial()), .Touching = true};
    }
    if (SurfaceBefore.has_value() && HasGroundWithinStepDown(Sim, Record, ObjectFilter, BodyFilter)) {
        return CharacterSupport{.Surface = *SurfaceBefore, .Touching = false};
    }
    return std::nullopt;
}

void StoreCharacterStepResults(
    TrackedCharacterRecord& Record,
    CharacterControllerRuntimeComponent& CharacterRun,
    const std::optional<CharacterSupport>& Support,
    bool DidJump,
    const core::WorldPosition64& StartPosition,
    f32 DeltaSec
) {
    const core::Vec3 RequestedVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
    // Also while the ground drops away faster than the character falls: it still sticks to that ground.
    const bool TouchesGround = Record.Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
    CharacterRun.GroundVelocityMps =
        TouchesGround && !DidJump ? FromJoltVec3(Record.Character->GetGroundVelocity()) : core::Vec3{0.0f};
    CharacterRun.GroundTravelM += core::DVec3{CharacterRun.GroundVelocityMps} * static_cast<f64>(DeltaSec);
    constexpr f32 BlockedHalfLifeSec = 0.05f;
    core::Vec3 BlockedMps = RequestedVelocity - core::Vec3{Record.LastPosition.OffsetFrom(StartPosition)} / DeltaSec;
    BlockedMps.y = 0.0f;
    CharacterRun.BlockedVelocityMps =
        glm::mix(BlockedMps, CharacterRun.BlockedVelocityMps, std::exp2(-DeltaSec / BlockedHalfLifeSec));
    CharacterRun.VelocityMps = RequestedVelocity - CharacterRun.BlockedVelocityMps;
    const core::Vec3 RequestedMove = RequestedVelocity - CharacterRun.GroundVelocityMps;
    const core::Vec3 Move = CharacterRun.MoveVelocityMps();
    CharacterRun.SpeedOverGroundMps =
        std::min(std::hypot(RequestedMove.x, RequestedMove.z), std::hypot(Move.x, Move.z));
    CharacterRun.IsGrounded = Support.has_value();
    CharacterRun.GroundSurface = Support.value_or(CharacterSupport{}).Surface;

    if (CharacterRun.State != CharacterMovementState::RecoveringFromRagdoll) {
        if (DidJump || (!Support.has_value() && RequestedVelocity.y > 0.25f)) {
            CharacterRun.State = CharacterMovementState::Jumping;
        } else if (!Support.has_value()) {
            CharacterRun.State = CharacterMovementState::Falling;
        } else if (CharacterRun.UsingCrouchShape) {
            CharacterRun.State = CharacterMovementState::Crouching;
        } else {
            CharacterRun.State = CharacterMovementState::Grounded;
        }
    }
}

// Horizontal velocity relative to the ground the character stands on.
[[nodiscard]] core::Vec3 FindHorizontalVelocity(
    const PhysicsWorld::ImplState& State,
    const TrackedCharacterRecord& Record,
    const CharacterMoveInputComponent& MoveIntent,
    const CharacterMoveDirection& Move,
    const std::optional<core::Vec3>& RootMotionM,
    std::optional<f32> AnimationTurnRad,
    std::optional<SurfaceType> Ground,
    const core::Vec3& CurrentVelocityMps,
    f32 DeltaSec
) {
    if (RootMotionM.has_value()) {
        return core::Vec3{RootMotionM->x / DeltaSec, 0.0f, RootMotionM->z / DeltaSec};
    }
    const CharacterControllerComponent& Controller = Record.AppliedController;
    const core::Vec3 Direction = AnimationTurnRad.has_value() && !MoveIntent.FacingYawRad.has_value()
        ? MoveDirectionFollowingFacing(Move.Direction, Record.LastRotation, Controller.TurnFollowsAnimationBlend)
        : Move.Direction;
    return AccelerateRelativeHorizontal(
        State,
        Controller,
        MoveIntent,
        Record.LastRotation,
        core::Vec3{CurrentVelocityMps.x, 0.0f, CurrentVelocityMps.z},
        Direction * (std::max(0.0f, MoveIntent.MoveSpeedMps) * Move.ClampedMagnitude),
        Ground,
        Move.ClampedMagnitude,
        DeltaSec
    );
}

// Half a tick of gravity: the character then flies the same arc at every tick rate.
[[nodiscard]] f32 TakeOffVelocityMps(f32 VelocityMps, const core::Vec3& GravityMps2, f32 DeltaSec) {
    return VelocityMps + 0.5f * GravityMps2.y * DeltaSec;
}

[[nodiscard]] core::Vec3 LaunchVelocity(
    const CharacterLaunchRequest& Launch,
    const core::Vec3& CurrentVelocityMps,
    const core::Vec3& GravityMps2,
    f32 DeltaSec
) {
    core::Vec3 VelocityMps = Launch.VelocityMps;
    if (Launch.KeepHorizontal) {
        VelocityMps += core::Vec3{CurrentVelocityMps.x, 0.0f, CurrentVelocityMps.z};
    }
    VelocityMps.y = TakeOffVelocityMps(VelocityMps.y, GravityMps2, DeltaSec);
    return VelocityMps;
}

void SlideThroughWorld(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Record,
    const core::Vec3& VelocityMps,
    const core::Vec3& GravityMps2,
    bool LeavesGround,
    const JPH::ObjectLayerFilter& ObjectFilter,
    const JPH::BodyFilter& BodyFilter,
    f32 DeltaSec
) {
    JPH::CharacterVirtual& Character = *Record.Character;
    JPH::Vec3 Velocity = ToJoltVec3(VelocityMps);
    if (Character.GetGroundState() == JPH::CharacterBase::EGroundState::OnSteepGround) {
        Velocity = Character.CancelVelocityTowardsSteepSlopes(Velocity);
    }
    Character.SetLinearVelocity(Velocity);

    const CharacterControllerComponent& Controller = Record.AppliedController;
    JPH::CharacterVirtual::ExtendedUpdateSettings Settings{};
    Settings.mStickToFloorStepDown =
        LeavesGround ? JPH::Vec3::sZero() : JPH::Vec3(0.0f, -Controller.StickToFloorStepDownM, 0.0f);
    Settings.mWalkStairsStepUp = JPH::Vec3(0.0f, Controller.MaxStepHeightM, 0.0f);
    Character.ExtendedUpdate(
        DeltaSec,
        ToJoltVec3(GravityMps2),
        Settings,
        JPH::BroadPhaseLayerFilter{},
        ObjectFilter,
        BodyFilter,
        JPH::ShapeFilter{},
        *Sim.TempAllocator
    );
}

// Others still bump into a character that another machine steers. What it presses against there gives way here, where
// this machine decides how things move.
void FollowRemoteCharacter(
    const PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld& TargetWorld,
    TrackedCharacterRecord& Record,
    const CharacterControllerRuntimeComponent& CharacterRun,
    const MaskedObjectLayerFilter& ObjectFilter,
    f32 DeltaSec
) {
    constexpr f32 MinPressingSpeedMps = 0.1f;
    Record.AppliedCrouchShape = CharacterRun.UsingCrouchShape;
    const bool IsMoved = ControllerMovesEntity(TargetWorld, Record.Entity, CharacterRun);
    SyncCharacterPresence(Sim, Record, IsMoved);
    SnapCharacterToTransform(TargetWorld, Record, SnapVelocity::Preserve);
    if (IsMoved && TargetWorld.IsHost() && glm::length(CharacterRun.BlockedVelocityMps) > MinPressingSpeedMps) {
        const QueryBodyExclusionFilter BodyFilter(
            Sim.Synced,
            PhysicsQueryFilter{.IgnoreSensors = true},
            Record.Character->GetInnerBodyID()
        );
        SlideThroughWorld(
            Sim,
            Record,
            CharacterRun.VelocityMps + CharacterRun.BlockedVelocityMps,
            State.Config.Gravity * Record.AppliedController.GravityScale,
            false,
            ObjectFilter,
            BodyFilter,
            DeltaSec
        );
        SnapCharacterToTransform(TargetWorld, Record, SnapVelocity::Preserve);
    }
    Record.Character->SetLinearVelocity(ToJoltVec3(CharacterRun.VelocityMps));
}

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
    const CharacterControllerComponent& Controller = Record.AppliedController;
    SyncCharacterPresence(Sim, Record, true);
    const QueryBodyExclusionFilter BodyFilter(
        Sim.Synced,
        PhysicsQueryFilter{.IgnoreSensors = true},
        Record.Character->GetInnerBodyID()
    );

    static const CharacterMoveInputComponent NoMoveInput{};
    const auto* AskedMoveInput = TargetWorld.TryGet<CharacterMoveInputComponent>(Record.Entity);
    const CharacterMoveInputComponent& MoveIntent = AskedMoveInput != nullptr ? *AskedMoveInput : NoMoveInput;
    const CharacterMoveDirection Move = ResolveMoveDirection(MoveIntent, IsRecoveringRagdoll);

    Record.Character->UpdateGroundVelocity();
    const std::optional<CharacterSupport> Support = FindSupport(
        Sim,
        Record,
        CharacterRun.IsGrounded ? std::optional(CharacterRun.GroundSurface) : std::nullopt,
        Move.Direction,
        ObjectFilter,
        BodyFilter
    );
    CharacterRun.CoyoteRemainingSec =
        Support.has_value() ? Controller.CoyoteTimeSec : std::max(0.0f, CharacterRun.CoyoteRemainingSec - DeltaSec);
    // Feet push off and gravity rests only where they touch.
    const std::optional<SurfaceType> Ground =
        Support.has_value() && Support->Touching ? std::optional(Support->Surface) : std::nullopt;
    const bool WantsJump = UpdateJumpTimers(
        CharacterRun,
        Controller,
        Requests.Jumps.contains(Entity) && !IsRecoveringRagdoll,
        Support.has_value(),
        DeltaSec
    );
    UpdateCrouchShape(Sim, Record, CharacterRun, MoveIntent.Crouch && Support.has_value(), ObjectFilter, BodyFilter);

    const auto Turn = Requests.Turns.find(Entity);
    const std::optional<f32> AnimationTurnRad =
        Turn != Requests.Turns.end() ? std::optional<f32>{Turn->second} : std::nullopt;
    const auto RootMotion = Requests.RootMotions.find(Entity);
    const core::Vec3 PreviousVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
    const core::Vec3 GroundVelocity =
        Ground.has_value() ? FromJoltVec3(Record.Character->GetGroundVelocity()) : core::Vec3{0.0f, 0.0f, 0.0f};
    const bool HasRootMotion = RootMotion != Requests.RootMotions.end();
    if (HasRootMotion) {
        TurnByRootMotion(Record, RootMotion->second.YawDeltaRad);
    }
    const core::Vec3 Horizontal = FindHorizontalVelocity(
        State,
        Record,
        MoveIntent,
        Move,
        HasRootMotion && !CharacterRun.IsLaunched ? std::optional(RootMotion->second.WorldDeltaM) : std::nullopt,
        AnimationTurnRad,
        Ground,
        PreviousVelocity - GroundVelocity,
        DeltaSec
    );

    const core::Vec3 GravityMps2 = State.Config.Gravity * Controller.GravityScale;
    const auto Launch = Requests.Launches.find(Entity);
    const bool Launches = Launch != Requests.Launches.end();
    const bool DidJump = !Launches && WantsJump && (Support.has_value() || CharacterRun.CoyoteRemainingSec > 0.0f) &&
        !CharacterRun.UsingCrouchShape;
    core::Vec3 VelocityMps = GroundVelocity + Horizontal;
    if (Launches) {
        VelocityMps = LaunchVelocity(Launch->second, PreviousVelocity, GravityMps2, DeltaSec);
    } else if (DidJump) {
        VelocityMps.y = TakeOffVelocityMps(GroundVelocity.y + Controller.JumpVelocityMps, GravityMps2, DeltaSec);
    } else {
        VelocityMps.y = Ground.has_value() ? GroundVelocity.y : PreviousVelocity.y + GravityMps2.y * DeltaSec;
    }
    const bool LeavesGround = DidJump || (Launches && VelocityMps.y > GroundVelocity.y);
    if (LeavesGround) {
        CharacterRun.JumpBufferRemainingSec = 0.0f;
        CharacterRun.CoyoteRemainingSec = 0.0f;
        CharacterRun.JumpTakeoffRemainingSec = 0.0f;
    }

    const core::WorldPosition64 StartPosition = FromJoltRVec3(Record.Character->GetPosition());
    SlideThroughWorld(Sim, Record, VelocityMps, GravityMps2, LeavesGround, ObjectFilter, BodyFilter, DeltaSec);
    const std::optional<core::Vec3> WantedFacing = FindWantedFacing(MoveIntent, Move, IsRecoveringRagdoll);
    if (WantedFacing.has_value() && !HasRootMotion) {
        TurnToward(Record, Controller, *WantedFacing, AnimationTurnRad, DeltaSec);
    }
    Record.LastPosition = FromJoltRVec3(Record.Character->GetPosition());
    StopRiseAtCeiling(Record, StartPosition, DeltaSec);
    const std::optional<SurfaceType> SurfaceBefore =
        Support.has_value() && !LeavesGround ? std::optional(Support->Surface) : std::nullopt;
    StoreCharacterStepResults(
        Record,
        CharacterRun,
        FindSupport(Sim, Record, SurfaceBefore, Move.Direction, ObjectFilter, BodyFilter),
        LeavesGround,
        StartPosition,
        DeltaSec
    );
    CharacterRun.IsLaunched = (Launches || CharacterRun.IsLaunched) && !CharacterRun.IsGrounded;
}

}  // namespace

void StepCharacters(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld TargetWorld,
    f32 DeltaSec
) {
    const CharacterStepRequests Requests = TakeCharacterStepRequests(TargetWorld);
    if (Sim.CharactersByEntity.empty() || DeltaSec <= 0.0f) {
        return;
    }

    const MaskedObjectLayerFilter ObjectFilter(State.CompiledLayers.CharacterCollisionMask());

    for (const auto& [Entity, RecordPtr] : Sim.CharactersByEntity) {
        TrackedCharacterRecord& Record = *RecordPtr;
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Record.Entity);
        if (Character == nullptr || CharacterRun == nullptr) {
            continue;
        }
        EndRecoveryWithRagdoll(TargetWorld, Record.Entity, *CharacterRun);
        if (!Character->Enabled) {
            continue;
        }

        if (TargetWorld.IsSteeredElsewhere(Record.Entity)) {
            FollowRemoteCharacter(State, Sim, TargetWorld, Record, *CharacterRun, ObjectFilter, DeltaSec);
            continue;
        }
        if (CharacterRun->State == CharacterMovementState::Ragdoll) {
            ParkCharacter(TargetWorld, Sim, Record, *CharacterRun, SnapVelocity::Preserve);
            continue;
        }
        const bool IsRecoveringRagdoll = CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll;
        if (TargetWorld.Has<CharacterExternalControlComponent>(Record.Entity)) {
            CharacterRun->State = CharacterMovementState::ExternalControl;
            ParkCharacter(TargetWorld, Sim, Record, *CharacterRun, SnapVelocity::Clear);
            continue;
        }
        if (CharacterRun->State == CharacterMovementState::ExternalControl) {
            CharacterRun->State = CharacterMovementState::Grounded;
            SnapCharacterToTransform(TargetWorld, Record, SnapVelocity::Clear);
        }
        if (const auto* const Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            WarnIfMovedByOthers(Sim, Record.Entity, *Transform, Record.LastPosition, Record.LastRotation);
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
        if (Character != nullptr && CharacterRun != nullptr &&
            !ControllerMovesEntity(TargetWorld, Record.Entity, *CharacterRun)) {
            continue;
        }
        const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity);
        if (CurrentTransform != nullptr && !TargetWorld.IsSteeredElsewhere(Record.Entity)) {
            auto Transform = *CurrentTransform;
            Transform.Position = Record.LastPosition;
            Transform.Rotation = Record.LastRotation;
            TargetWorld.Set(Record.Entity, Transform);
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
            !ControllerMovesEntity(TargetWorld, Record.Entity, *CharacterRun)) {
            continue;
        }
        const f32 Rad = Record.AppliedController.CapsuleRadiusM;
        const f32 HalfH = Record.AppliedCrouchShape ? Record.AppliedController.CrouchCylinderHalfHeightM
                                                    : Record.AppliedController.StandingCylinderHalfHeightM;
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

core::Json InspectCharacters(const JoltSimulationState& Sim, const world::World& TargetWorld) {
    core::Json Array = core::Json::MakeArray();
    for (const auto& [Entity, _] : Sim.CharactersByEntity) {
        const auto* CharacterRun = TargetWorld.TryGet<CharacterControllerRuntimeComponent>(Entity);
        const CharacterControllerRuntimeComponent Shown =
            CharacterRun != nullptr ? *CharacterRun : CharacterControllerRuntimeComponent{};
        Array.PushBack({
            {"entity_index", Entity.Index},
            {"state", core::EnumName(Shown.State)},
            {"grounded", Shown.IsGrounded},
        });
    }
    return Array;
}

void SetTrackedCharacterPresence(JoltSimulationState& Sim, world::EntityId Entity, bool ActiveInWorld) {
    const auto Found = Sim.CharactersByEntity.find(Entity);
    if (Found != Sim.CharactersByEntity.end()) {
        SyncCharacterPresence(Sim, *Found->second, ActiveInWorld);
    }
}

void TeleportTrackedCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
) {
    const core::Quat SafeRotation = SafeNormalizeQuat(Rotation);
    const auto Found = Sim.CharactersByEntity.find(Entity);
    if (Found != Sim.CharactersByEntity.end()) {
        TrackedCharacterRecord& Record = *Found->second;
        Record.LastPosition = Position;
        Record.LastRotation = SafeRotation;
        Record.Character->SetPosition(ToJoltRVec3(Position));
        Record.Character->SetRotation(ToJoltQuat(SafeRotation));
        Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
    }
    if (auto BodyIt = Sim.BodiesByEntity.find(Entity); BodyIt != Sim.BodiesByEntity.end()) {
        BodyIt->second.LastPosition = Position;
        BodyIt->second.LastRotation = SafeRotation;
    }
}

}  // namespace plana::physics
