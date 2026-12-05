#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <numbers>

#include "PhysicsWorldInternal.h"
#include "plana/core/EnumNames.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::physics {

core::GroundMoveLimits GroundMoveLimitsOf(const CharacterTuningParams& Tuning) {
    return core::GroundMoveLimits{
        .AccelerationMps2 = Tuning.GroundAccelerationMps2,
        .DecelerationMps2 = Tuning.GroundDecelerationMps2,
        .TurnRateRadPerSec = glm::radians(Tuning.TurnSpeedDegPerSec),
        .TurnFrictionPerSec = Tuning.GroundTurnFrictionPerSec,
        .FaceBeforeAccelerating = Tuning.FaceBeforeAccelerating,
    };
}

namespace {

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildFootAnchoredCapsule(JoltSimulationState& Sim, f32 Radius, f32 HalfHeight) {
    const f32 SafeR = std::max(0.08f, Radius);
    const f32 SafeHh = std::max(0.05f, HalfHeight);
    const SurfacePhysicsMaterial* CharacterMaterial =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();

    JPH::CapsuleShapeSettings CapSettings(SafeHh, SafeR, CharacterMaterial);
    auto CapResult = CapSettings.Create();
    JPH::RotatedTranslatedShapeSettings OffsetSettings(
        JPH::Vec3(0.0f, SafeHh + SafeR, 0.0f),
        JPH::Quat::sIdentity(),
        CapResult.Get()
    );
    return OffsetSettings.Create().Get();
}

}  // namespace

const core::TypeDescriptor& CharacterTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterTuningParams>(
            "CharacterTuningParams",
            "Declarative Jolt CharacterVirtual locomotion tuning."
        )
            .Field("CapsuleRadiusM", &CharacterTuningParams::CapsuleRadiusM)
            .Range(0.05, 2.0)
            .Step(0.01)
            .Field("StandingCapsuleHalfHeightM", &CharacterTuningParams::StandingCapsuleHalfHeightM)
            .Range(0.0, 3.0)
            .Step(0.01)
            .Field("CrouchCapsuleHalfHeightM", &CharacterTuningParams::CrouchCapsuleHalfHeightM)
            .Range(0.0, 3.0)
            .Step(0.01)
            .Field("CharacterMassKg", &CharacterTuningParams::CharacterMassKg)
            .AtLeast(0.1)
            .Step(1.0)
            .Field("MaxPushStrengthN", &CharacterTuningParams::MaxPushStrengthN)
            .AtLeast(0.0)
            .Step(10.0)
            .Field("WalkSpeedMps", &CharacterTuningParams::WalkSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("SprintSpeedMps", &CharacterTuningParams::SprintSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("CrouchSpeedMps", &CharacterTuningParams::CrouchSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("GroundAccelerationMps2", &CharacterTuningParams::GroundAccelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("GroundDecelerationMps2", &CharacterTuningParams::GroundDecelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("AirControlAccelerationMps2", &CharacterTuningParams::AirControlAccelerationMps2)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("GroundTurnFrictionPerSec", &CharacterTuningParams::GroundTurnFrictionPerSec)
            .AtLeast(0.0)
            .Step(0.5)
            .Field("FaceBeforeAccelerating", &CharacterTuningParams::FaceBeforeAccelerating)
            .Field("JumpVelocityMps", &CharacterTuningParams::JumpVelocityMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("CoyoteTimeSec", &CharacterTuningParams::CoyoteTimeSec)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("JumpBufferTimeSec", &CharacterTuningParams::JumpBufferTimeSec)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("GravityScale", &CharacterTuningParams::GravityScale)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("MaxSlopeAngleDeg", &CharacterTuningParams::MaxSlopeAngleDeg)
            .Range(0.0, 90.0)
            .Step(0.5)
            .Field("MaxStepHeightM", &CharacterTuningParams::MaxStepHeightM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("StickToFloorStepDownM", &CharacterTuningParams::StickToFloorStepDownM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("PerchRadiusM", &CharacterTuningParams::PerchRadiusM)
            .AtLeast(0.0)
            .Step(0.01)
            .Field("TurnSpeedDegPerSec", &CharacterTuningParams::TurnSpeedDegPerSec)
            .AtLeast(0.0)
            .Step(5.0)
            .Field("TurnFollowsAnimationBlend", &CharacterTuningParams::TurnFollowsAnimationBlend)
            .Range(0.0, 1.0)
            .Step(0.05)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterControllerComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerComponent>(
            "CharacterController",
            "3rd-person Jolt CharacterVirtual locomotion controller."
        )
            .Field("Enabled", &CharacterControllerComponent::Enabled)
            .Field("PlayerControlled", &CharacterControllerComponent::PlayerControlled)
            .Field("TuningProfile", &CharacterControllerComponent::TuningProfile)
            .Field("MoveInput", &CharacterControllerComponent::MoveInput, CommandFlags)
            .Field("ReferenceYawRad", &CharacterControllerComponent::ReferenceYawRad, CommandFlags)
            .Field("SprintHeld", &CharacterControllerComponent::SprintHeld, CommandFlags)
            .Field("CrouchHeld", &CharacterControllerComponent::CrouchHeld, CommandFlags)
            .Field("JumpRequested", &CharacterControllerComponent::JumpRequested, CommandFlags)
            .Field("InteractRequested", &CharacterControllerComponent::InteractRequested, CommandFlags)
            .EnumField("State", &CharacterControllerComponent::State, TelemetryFlags)
            .Field("Velocity", &CharacterControllerComponent::Velocity, TelemetryFlags)
            .Field("HorizontalSpeedMps", &CharacterControllerComponent::HorizontalSpeedMps, TelemetryFlags)
            .Field("IsGrounded", &CharacterControllerComponent::IsGrounded, TelemetryFlags)
            .EnumField("GroundSurface", &CharacterControllerComponent::GroundSurface, TelemetryFlags)
            .Field("CoyoteTimerSec", &CharacterControllerComponent::CoyoteTimerSec, TelemetryFlags)
            .Field("JumpBufferTimerSec", &CharacterControllerComponent::JumpBufferTimerSec, TelemetryFlags)
            .Field("UsingCrouchShape", &CharacterControllerComponent::UsingCrouchShape, TelemetryFlags)
            .Field("BlockedVelocityMps", &CharacterControllerComponent::BlockedVelocityMps, TelemetryFlags)
            .Field("ExternalControlActive", &CharacterControllerComponent::ExternalControlActive, CommandFlags)
            .Build();
    return Descriptor;
}

bool CharacterTuningTraits::Validate(const Params& Candidate, std::string& OutError) {
    if (Candidate.CapsuleRadiusM < 0.08f || Candidate.StandingCapsuleHalfHeightM < 0.10f ||
        Candidate.CrouchCapsuleHalfHeightM < 0.05f ||
        Candidate.CrouchCapsuleHalfHeightM > Candidate.StandingCapsuleHalfHeightM || Candidate.CharacterMassKg < 5.0f ||
        Candidate.WalkSpeedMps < 0.1f || Candidate.SprintSpeedMps < Candidate.WalkSpeedMps ||
        Candidate.MaxStepHeightM < 0.0f || Candidate.StickToFloorStepDownM < 0.0f || Candidate.PerchRadiusM < 0.0f ||
        Candidate.PerchRadiusM > Candidate.CapsuleRadiusM) {
        OutError = "character_tuning constraints violated";
        return false;
    }
    return true;
}

namespace {

// A rounded capsule foot also touches a ledge edge on the way up, and Jolt reports that as ground. Standing needs the
// character to not be moving away from what it touches, or it could jump again in mid-air.
[[nodiscard]] bool IsStandingOnGround(const JPH::CharacterVirtual& Character) {
    constexpr f32 MaxSeparationSpeedMps = 0.1f;  // Rounding noise, the same tolerance as Jolt's character sample.
    return Character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround &&
        Character.GetLinearVelocity().GetY() - Character.GetGroundVelocity().GetY() < MaxSeparationSpeedMps;
}

// Facing step of a character whose facing follows the animation by Blend: the animation's own turn mixed with the
// capsule's own step. The animation never carries the facing past the target, and turns away from it only in a
// near reversal (either way round is then fair); whatever the animation does, the facing keeps turning toward the
// target at MinOwnTurnShare of its own pace, so a clip that never turns cannot hold the character facing the wrong way.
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

// Where a character whose facing follows the animation by Blend heads: it walks where its body faces (Blend 1) or
// where the input points (0). A reversal (input more than a right angle off the facing) keeps the input, so the
// character brakes into the turn instead of walking off the wrong way.
[[nodiscard]] core::Vec3 MoveDirectionFollowingFacing(
    const core::Vec3& MoveDirection,
    const core::Quat& Rotation,
    f32 Blend
) {
    const core::Vec3 LocalInput = glm::inverse(SafeNormalizeQuat(Rotation)) * MoveDirection;
    const f32 OffRad = std::atan2(LocalInput.x, LocalInput.z);
    if (std::abs(OffRad) > std::numbers::pi_v<f32> * 0.5f) {
        return MoveDirection;
    }
    const f32 KeptRad = OffRad * (1.0f - std::clamp(Blend, 0.0f, 1.0f));
    const f32 Length = glm::length(core::Vec2{MoveDirection.x, MoveDirection.z});
    return SafeNormalizeQuat(Rotation) * core::Vec3{std::sin(KeptRad) * Length, 0.0f, std::cos(KeptRad) * Length};
}

[[nodiscard]] f32 MaxSlopeAngleRad(const CharacterTuningParams& Tuning) {
    return core::ToRadians(std::clamp(Tuning.MaxSlopeAngleDeg, core::Degrees{15.0f}, core::Degrees{80.0f})).Value;
}

// True when the character stands only on a ledge edge under the rim of its round capsule bottom, with its axis more
// than PerchRadiusM past the edge and no ground under the axis. Jolt counts such a contact as ground (the ledge top is
// flat), so the character would hang in the air beside the ledge; it is treated as not standing and slides off.
// Unreal does the same with its perch radius. Steering onto the ledge keeps it standing, so the capsule can still ride
// up onto a low ledge.
[[nodiscard]] bool IsPerchedOnEdge(
    const JoltSimulationState& Sim,
    const JPH::CharacterVirtual& Character,
    const CharacterTuningParams& Tuning,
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
    // Ground under the axis counts when it is within the gap the round bottom leaves over the steepest walkable slope
    // (0.145 m for a 0.35 m radius on 45 degrees), plus a margin.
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
    const u64 Key = Entity.Pack64();
    const auto Found = Sim.CharactersByEntity.find(Key);
    if (Found == Sim.CharactersByEntity.end()) {
        return;
    }

    TrackedCharacterRecord& Record = *Found->second;
    if (Record.RegisteredInVsCharacter && Record.Character != nullptr) {
        Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
        Record.RegisteredInVsCharacter = false;
    }
    Record.Character = nullptr;
    if (const auto BodyIt = Sim.BodiesByEntity.find(Key);
        BodyIt != Sim.BodiesByEntity.end() && BodyIt->second.Owner == BodyOwnerKind::CharacterInner) {
        Sim.BodiesByEntity.erase(BodyIt);
    }
    Sim.CharactersByEntity.erase(Found);
}

void DestroyAllTrackedCharacters(JoltSimulationState& Sim) {
    std::vector<u64> Keys;
    Keys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        Keys.push_back(Key);
    }
    std::ranges::sort(Keys);
    for (const u64 Key : Keys) {
        DestroyTrackedCharacter(Sim, world::EntityId::Unpack64(Key));
    }
    Sim.NextCharacterId = 1u;
}

void SyncCharactersFromWorld(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 /*FixedDeltaSec*/
) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncCharactersFromWorld");

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        const world::EntityId Entity = world::EntityId::Unpack64(Key);
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
        if (!TargetWorld.IsAlive(Entity) || Transform == nullptr || Character == nullptr || !Character->Enabled ||
            Sim.VehiclesByEntity.contains(Key)) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        DestroyTrackedCharacter(Sim, world::EntityId::Unpack64(Key));
    }

    const u32 CharacterCollideMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
        LayerBit(PhysicsLayer::VehicleChassis);
    const MaskedObjectLayerFilter ObjectFilter(CharacterCollideMask);

    TargetWorld.EachDeterministic<world::TransformComponent, CharacterControllerComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const CharacterControllerComponent& Character) {
            if (!Character.Enabled) {
                return;
            }
            const u64 Key = Entity.Pack64();
            if (Sim.VehiclesByEntity.contains(Key)) {
                PLANA_LOG_WARN(
                    "Physics",
                    "Entity #{} has both enabled Vehicle and CharacterController; "
                    "skipping CharacterController",
                    Entity.Index
                );
                return;
            }
            const CharacterTuningParams& Tuning = State.CharacterTuning.GetProfile(Character.TuningProfile);
            const core::Quat SafeRotation = SafeNormalizeQuat(Transform.Rotation);

            auto ExistingIt = Sim.CharactersByEntity.find(Key);
            if (ExistingIt == Sim.CharactersByEntity.end()) {
                // CharacterInner takes authoritative ownership over any StandaloneCollider on this
                // entity.
                if (const auto OldBodyIt = Sim.BodiesByEntity.find(Key); OldBodyIt != Sim.BodiesByEntity.end()) {
                    if (OldBodyIt->second.Owner == BodyOwnerKind::StandaloneCollider &&
                        !OldBodyIt->second.BodyId.IsInvalid()) {
                        BodyInterface.RemoveBody(OldBodyIt->second.BodyId);
                        BodyInterface.DestroyBody(OldBodyIt->second.BodyId);
                    }
                    Sim.BodiesByEntity.erase(OldBodyIt);
                }

                auto Record = std::make_unique<TrackedCharacterRecord>();
                Record->Entity = Entity;
                Record->ProfileName = Character.TuningProfile;
                Record->ActiveTuning = Tuning;
                Record->AppliedTuningRevision = State.CharacterTuning.GetRevision();
                Record->StandingShape =
                    BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM, Tuning.StandingCapsuleHalfHeightM);
                Record->CrouchingShape =
                    BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM, Tuning.CrouchCapsuleHalfHeightM);
                Record->LastPosition = Transform.Position;
                Record->LastRotation = SafeRotation;
                Record->CachedState = Character.State;
                Record->CachedGrounded = Character.IsGrounded;

                // A rebuilt record resumes from the carried component state (stance, velocity).
                Record->AppliedCrouchShape = Character.UsingCrouchShape;
                const JPH::RefConst<JPH::Shape> InitialShape =
                    Record->AppliedCrouchShape ? Record->CrouchingShape : Record->StandingShape;

                JPH::CharacterVirtualSettings CharacterSettings;
                CharacterSettings.mID = JPH::CharacterID(Sim.NextCharacterId++);
                CharacterSettings.mShape = InitialShape;
                const bool InitiallyActive = !Character.ExternalControlActive &&
                    (Character.State != CharacterMovementState::ExternalControl) &&
                    (Character.State != CharacterMovementState::Ragdoll);
                CharacterSettings.mInnerBodyShape = InitiallyActive ? InitialShape : Sim.EmptyCharacterShape;
                CharacterSettings.mInnerBodyLayer = ToObjectLayer(PhysicsLayer::Character);
                CharacterSettings.mMass = std::max(5.0f, Tuning.CharacterMassKg);
                CharacterSettings.mMaxStrength = std::max(10.0f, Tuning.MaxPushStrengthN);
                CharacterSettings.mMaxSlopeAngle = MaxSlopeAngleRad(Tuning);
                CharacterSettings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -Tuning.CapsuleRadiusM);
                CharacterSettings.mEnhancedInternalEdgeRemoval = true;

                Record->Character = new JPH::CharacterVirtual(
                    &CharacterSettings,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(SafeRotation),
                    Key,
                    &Sim.JoltSystem
                );
                if (InitiallyActive) {
                    Record->Character->SetLinearVelocity(ToJoltVec3(Character.Velocity));
                }
                Record->Character->SetListener(&Sim.CharacterContactCollector);
                Record->Character->SetCharacterVsCharacterCollision(&Sim.CharacterVsCharacter);

                const JPH::BodyID InnerId = Record->Character->GetInnerBodyID();
                if (!InnerId.IsInvalid()) {
                    BodyInterface.SetUserData(InnerId, Key);
                    {
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), InnerId);
                        if (Lock.Succeeded()) {
                            Lock.GetBody().SetAllowSleeping(false);
                        }
                    }
                    Sim.BodiesByEntity[Key] = TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = InnerId,
                        .MotionKind = BodyMotionKind::Kinematic,
                        .Layer = PhysicsLayer::Character,
                        .Surface = SurfaceType::Character,
                        .Owner = BodyOwnerKind::CharacterInner,
                        .LastPosition = Transform.Position,
                        .LastRotation = SafeRotation,
                    };
                }

                SyncCharacterPresence(
                    Sim,
                    *Record,
                    !Character.ExternalControlActive && (Character.State != CharacterMovementState::ExternalControl) &&
                        (Character.State != CharacterMovementState::Ragdoll)
                );
                Sim.CharactersByEntity.emplace(Key, std::move(Record));
                return;
            }

            TrackedCharacterRecord& Record = *ExistingIt->second;
            Record.CachedState = Character.State;
            Record.CachedGrounded = Character.IsGrounded;

            const bool ActiveInPhysics = !Character.ExternalControlActive &&
                (Character.State != CharacterMovementState::ExternalControl) &&
                (Character.State != CharacterMovementState::Ragdoll);

            if (Record.AppliedTuningRevision != State.CharacterTuning.GetRevision() ||
                Record.ProfileName != Character.TuningProfile) {
                Record.ProfileName = Character.TuningProfile;
                Record.ActiveTuning = Tuning;
                Record.AppliedTuningRevision = State.CharacterTuning.GetRevision();
                Record.StandingShape =
                    BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM, Tuning.StandingCapsuleHalfHeightM);
                Record.CrouchingShape =
                    BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM, Tuning.CrouchCapsuleHalfHeightM);
                if (Record.Character != nullptr) {
                    Record.Character->SetMass(std::max(5.0f, Tuning.CharacterMassKg));
                    Record.Character->SetMaxStrength(std::max(10.0f, Tuning.MaxPushStrengthN));
                    Record.Character->SetMaxSlopeAngle(
                        core::ToRadians(std::clamp(Tuning.MaxSlopeAngleDeg, core::Degrees{15.0f}, core::Degrees{80.0f}))
                            .Value
                    );
                    Record.Character->SetSupportingVolume(JPH::Plane(JPH::Vec3::sAxisY(), -Tuning.CapsuleRadiusM));
                    const JPH::Shape* TargetShape =
                        Record.AppliedCrouchShape ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
                    const QueryBodyExclusionFilter BodyFilter(
                        Record.Character->GetInnerBodyID(),
                        JPH::BodyID{},
                        true,
                        &Sim.JoltSystem.GetBodyLockInterface()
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

            // Detect external ECS teleports when not suspended by external control or ragdoll.
            if (ActiveInPhysics) {
                const bool Teleported = (Transform.Position.DistanceSquaredTo(Record.LastPosition) > 1e-8) ||
                    (std::abs(glm::dot(SafeRotation, SafeNormalizeQuat(Record.LastRotation))) < 0.99999f);
                if (Teleported && Record.Character != nullptr) {
                    Record.Character->SetPosition(ToJoltRVec3(Transform.Position));
                    Record.Character->SetRotation(ToJoltQuat(SafeRotation));
                    Record.LastPosition = Transform.Position;
                    Record.LastRotation = SafeRotation;
                }
            }
        }
    );
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void StepCharacters(
    PhysicsWorld& /*Physics*/,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
) {
    if (Sim.CharactersByEntity.empty() || FixedDeltaSec <= 0.0) {
        return;
    }

    const auto DeltaSec = static_cast<f32>(FixedDeltaSec);

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    const u32 CharacterCollideMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
        LayerBit(PhysicsLayer::VehicleChassis);
    const MaskedObjectLayerFilter ObjectFilter(CharacterCollideMask);

    for (const u64 Key : SortedKeys) {
        TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        if (Character == nullptr || !Character->Enabled || Record.Character == nullptr) {
            continue;
        }

        const CharacterTuningParams& Tuning = Record.ActiveTuning;

        // 0. Active Jolt Ragdoll owns entity collision & transform; keep CharacterVirtual dormant.
        if (Character->State == CharacterMovementState::Ragdoll) {
            Character->InteractRequested = false;
            Character->JumpRequested = false;
            Character->HasPendingRootMotion = false;
            Character->PendingRootMotionWorldDelta = core::Vec3{0.0f, 0.0f, 0.0f};
            Character->PendingRootMotionYawDeltaRad = 0.0f;
            Character->HasPendingAnimationTurn = false;
            Character->PendingAnimationTurnYawDeltaRad = 0.0f;
            Character->HorizontalSpeedMps = 0.0f;
            Character->IsGrounded = false;
            SyncCharacterPresence(Sim, Record, false);
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
            }
            Record.CachedState = Character->State;
            Record.CachedGrounded = false;
            continue;
        }

        // 0b. RecoveringFromRagdoll stand-up window (suppresses player input until get-up
        // finishes).
        const bool IsRecoveringRagdoll = (Character->State == CharacterMovementState::RecoveringFromRagdoll);
        if (IsRecoveringRagdoll) {
            Character->InteractRequested = false;
            Character->JumpRequested = false;
            Character->StateTimerSec += DeltaSec;
            const f32 RecoverDuration = std::max(0.05f, Character->RecoveryDurationSec);
            if (Character->StateTimerSec >= RecoverDuration) {
                Character->State = CharacterMovementState::Grounded;
                Character->StateTimerSec = 0.0f;
                if (auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Record.Entity)) {
                    if (Ragdoll->IsRecovering()) {
                        Ragdoll->State = RagdollState::Inactive;
                    }
                }
            }
        }

        // 1. External gameplay ownership (mounting, cutscenes, ladders, etc.): suspend
        // CharacterVirtual stepping and mirror ECS transform into the dormant virtual character.
        if (Character->ExternalControlActive) {
            Character->State = CharacterMovementState::ExternalControl;
            Character->JumpRequested = false;
            Character->HasPendingRootMotion = false;
            Character->PendingRootMotionWorldDelta = core::Vec3{0.0f, 0.0f, 0.0f};
            Character->PendingRootMotionYawDeltaRad = 0.0f;
            Character->HasPendingAnimationTurn = false;
            Character->PendingAnimationTurnYawDeltaRad = 0.0f;
            Character->HorizontalSpeedMps = 0.0f;
            Character->IsGrounded = false;
            SyncCharacterPresence(Sim, Record, false);
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
            }
            Record.CachedState = Character->State;
            Record.CachedGrounded = false;
            continue;
        }
        if (Character->State == CharacterMovementState::ExternalControl) {
            Character->State = CharacterMovementState::Grounded;
            Character->StateTimerSec = 0.0f;
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
            }
        }

        // 2. On-Foot JPH::CharacterVirtual locomotion, stance, coyote/jump, and stair climb.
        Character->InteractRequested = false;
        SyncCharacterPresence(Sim, Record, true);
        const QueryBodyExclusionFilter
            BodyFilter(Record.Character->GetInnerBodyID(), JPH::BodyID{}, true, &Sim.JoltSystem.GetBodyLockInterface());

        // Camera-relative XZ movement basis (+Z forward at Yaw=0, -X screen-right in RH +Y up).
        const f32 ReferenceYaw = Character->ReferenceYawRad.Value;
        const core::Vec3 ForwardBasis{std::sin(ReferenceYaw), 0.0f, std::cos(ReferenceYaw)};
        const core::Vec3 RightBasis{-std::cos(ReferenceYaw), 0.0f, std::sin(ReferenceYaw)};
        const core::Vec2 EffectiveMoveInput = IsRecoveringRagdoll ? core::Vec2{0.0f, 0.0f} : Character->MoveInput;
        core::Vec3 MoveDirection = RightBasis * EffectiveMoveInput.x + ForwardBasis * EffectiveMoveInput.y;
        const f32 InputMagnitude = glm::length(MoveDirection);
        const f32 ClampedMagnitude = std::clamp(InputMagnitude, 0.0f, 1.0f);
        if (InputMagnitude > 1e-4f) {
            MoveDirection /= InputMagnitude;
        } else {
            MoveDirection = core::Vec3{0.0f, 0.0f, 0.0f};
        }

        Record.Character->UpdateGroundVelocity();
        const bool OnSupportedGround = IsStandingOnGround(*Record.Character) &&
            !IsPerchedOnEdge(Sim, *Record.Character, Tuning, MoveDirection, ObjectFilter, BodyFilter);

        SurfaceType GroundSurf = SurfaceType::Default;
        if (OnSupportedGround) {
            GroundSurf = ExtractMaterialSurface(Record.Character->GetGroundMaterial());
            Character->CoyoteTimerSec = Tuning.CoyoteTimeSec;
        } else {
            Character->CoyoteTimerSec = std::max(0.0f, Character->CoyoteTimerSec - DeltaSec);
        }

        if (Character->JumpRequested) {
            Character->JumpBufferTimerSec = Tuning.JumpBufferTimeSec;
            Character->JumpRequested = false;
        } else {
            Character->JumpBufferTimerSec = std::max(0.0f, Character->JumpBufferTimerSec - DeltaSec);
        }

        // Stance shape switch (Standing <-> Crouching) with overhead clearance check on stand-up.
        const bool WantsCrouch = Character->CrouchHeld && OnSupportedGround;
        if (WantsCrouch != Character->UsingCrouchShape) {
            const JPH::Shape* DesiredShape =
                WantsCrouch ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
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
                Character->UsingCrouchShape = WantsCrouch;
                SyncCharacterPresence(Sim, Record, true);
            }
        }

        f32 TargetSpeed = Tuning.WalkSpeedMps;
        if (Character->UsingCrouchShape) {
            TargetSpeed = Tuning.CrouchSpeedMps;
        } else if (Character->SprintHeld) {
            TargetSpeed = Tuning.SprintSpeedMps;
        }

        bool UsedRootMotionStep = false;
        core::Vec3 DesiredHorizontalVelocity =
            (Character->HasPendingAnimationTurn
                 ? MoveDirectionFollowingFacing(MoveDirection, Record.LastRotation, Tuning.TurnFollowsAnimationBlend)
                 : MoveDirection) *
            (TargetSpeed * ClampedMagnitude);
        if (Character->HasPendingRootMotion && DeltaSec > 1e-5f) {
            if (std::abs(Character->PendingRootMotionYawDeltaRad) > 1e-6f) {
                const core::Quat YawDelta =
                    glm::angleAxis(Character->PendingRootMotionYawDeltaRad, core::Vec3{0.0f, 1.0f, 0.0f});
                Record.LastRotation = SafeNormalizeQuat(YawDelta * Record.LastRotation);
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
            }
            DesiredHorizontalVelocity = core::Vec3{
                Character->PendingRootMotionWorldDelta.x / DeltaSec,
                0.0f,
                Character->PendingRootMotionWorldDelta.z / DeltaSec,
            };
            UsedRootMotionStep = true;
            Character->HasPendingRootMotion = false;
            Character->PendingRootMotionWorldDelta = core::Vec3{0.0f, 0.0f, 0.0f};
            Character->PendingRootMotionYawDeltaRad = 0.0f;
        }

        const core::Vec3 PreviousVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
        const core::Vec3 GroundVelocity =
            OnSupportedGround ? FromJoltVec3(Record.Character->GetGroundVelocity()) : core::Vec3{0.0f, 0.0f, 0.0f};
        core::Vec3 RelativeHorizontal{
            PreviousVelocity.x - GroundVelocity.x,
            0.0f,
            PreviousVelocity.z - GroundVelocity.z
        };

        if (UsedRootMotionStep) {
            RelativeHorizontal = DesiredHorizontalVelocity;
        } else {
            core::GroundMoveLimits Limits{
                .AccelerationMps2 = Tuning.AirControlAccelerationMps2,
                .DecelerationMps2 = Tuning.AirControlAccelerationMps2,
            };
            if (OnSupportedGround) {
                const f32 SurfaceTraction = std::clamp(State.Surfaces.Get(GroundSurf).TireGripMultiplier, 0.15f, 1.5f);
                Limits = GroundMoveLimitsOf(Tuning);
                Limits.AccelerationMps2 *= SurfaceTraction;
                Limits.DecelerationMps2 *= SurfaceTraction;
            }
            const core::Vec3 Facing = SafeNormalizeQuat(Record.LastRotation) * core::Vec3{0.0f, 0.0f, 1.0f};
            const core::Vec2 Planar = core::StepGroundVelocity(
                core::Vec2{RelativeHorizontal.x, RelativeHorizontal.z},
                core::Vec2{DesiredHorizontalVelocity.x, DesiredHorizontalVelocity.z},
                glm::normalize(core::Vec2{Facing.x, Facing.z} + core::Vec2{0.0f, 1e-6f}),
                ClampedMagnitude > 0.01f,
                Limits,
                DeltaSec
            );
            RelativeHorizontal = core::Vec3{Planar.x, 0.0f, Planar.y};
        }

        const core::Vec3 EffectiveGravity = State.Config.Gravity * Tuning.GravityScale;
        f32 NextVerticalVelocity = OnSupportedGround ? GroundVelocity.y : PreviousVelocity.y;

        bool DidJump = false;
        if (Character->JumpBufferTimerSec > 0.0f && Character->CoyoteTimerSec > 0.0f && !Character->UsingCrouchShape) {
            NextVerticalVelocity = GroundVelocity.y + Tuning.JumpVelocityMps;
            Character->JumpBufferTimerSec = 0.0f;
            Character->CoyoteTimerSec = 0.0f;
            DidJump = true;
        } else if (!OnSupportedGround || glm::length(RelativeHorizontal) > 1e-3f) {
            // Standing still needs no push into the ground: on a slope it would creep downhill.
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

        // Smooth character facing rotation toward horizontal movement direction.
        if (ClampedMagnitude > 0.05f) {
            const core::Quat Rotation = SafeNormalizeQuat(Record.LastRotation);
            const core::Vec3 LocalTarget = glm::inverse(Rotation) * MoveDirection;
            const f32 RemainingRad = std::atan2(LocalTarget.x, LocalTarget.z);
            const f32 OwnStepRad =
                core::FacingTurnStepRad(RemainingRad, glm::radians(Tuning.TurnSpeedDegPerSec), DeltaSec);
            const f32 StepRad = Character->HasPendingAnimationTurn ? FacingStepFollowingAnimation(
                                                                         RemainingRad,
                                                                         OwnStepRad,
                                                                         Character->PendingAnimationTurnYawDeltaRad,
                                                                         Tuning.TurnFollowsAnimationBlend
                                                                     )
                                                                   : OwnStepRad;
            Record.LastRotation = SafeNormalizeQuat(glm::angleAxis(StepRad, core::Vec3{0.0f, 1.0f, 0.0f}) * Rotation);
            Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
        }
        Character->HasPendingAnimationTurn = false;
        Character->PendingAnimationTurnYawDeltaRad = 0.0f;

        Record.LastPosition = FromJoltRVec3(Record.Character->GetPosition());

        const bool PostGrounded = IsStandingOnGround(*Record.Character) &&
            !IsPerchedOnEdge(Sim, *Record.Character, Tuning, MoveDirection, ObjectFilter, BodyFilter);
        const core::Vec3 SolvedVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
        Character->Velocity = SolvedVelocity;
        Character->HorizontalSpeedMps =
            std::sqrt(SolvedVelocity.x * SolvedVelocity.x + SolvedVelocity.z * SolvedVelocity.z);
        if (DeltaSec > 0.0f) {
            constexpr f32 HalfLifeSec = 0.05f;
            core::Vec3 BlockedMps =
                SolvedVelocity - core::Vec3{Record.LastPosition.OffsetFrom(StartPosition)} / DeltaSec;
            BlockedMps.y = 0.0f;
            Character->BlockedVelocityMps =
                glm::mix(BlockedMps, Character->BlockedVelocityMps, std::exp2(-DeltaSec / HalfLifeSec));
        }
        Character->IsGrounded = PostGrounded;
        Character->GroundSurface =
            PostGrounded ? ExtractMaterialSurface(Record.Character->GetGroundMaterial()) : SurfaceType::Default;

        if (Character->State != CharacterMovementState::RecoveringFromRagdoll) {
            if (DidJump || (!PostGrounded && SolvedVelocity.y > 0.25f)) {
                Character->State = CharacterMovementState::Jumping;
            } else if (!PostGrounded) {
                Character->State = CharacterMovementState::Falling;
            } else if (Character->UsingCrouchShape) {
                Character->State = CharacterMovementState::Crouching;
            } else {
                Character->State = CharacterMovementState::Grounded;
            }
        }
        Record.CachedState = Character->State;
        Record.CachedGrounded = Character->IsGrounded;
    }
}

void SyncCharactersToWorld(PhysicsWorld::ImplState& /*State*/, JoltSimulationState& Sim, world::World& TargetWorld) {
    if (Sim.CharactersByEntity.empty()) {
        return;
    }

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        if (!TargetWorld.IsAlive(Record.Entity)) {
            continue;
        }
        if (const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity)) {
            if (Character->State == CharacterMovementState::Ragdoll ||
                Character->State == CharacterMovementState::ExternalControl || Character->ExternalControlActive) {
                continue;
            }
        }
        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            Transform->Position = Record.LastPosition;
            Transform->Rotation = Record.LastRotation;
        }
        if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
            BodyIt->second.LastPosition = Record.LastPosition;
            BodyIt->second.LastRotation = Record.LastRotation;
        }
    }
}

void EmitCharacterDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders && !Settings.DrawVelocities) {
        return;
    }
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        if (Record.LastPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
            continue;
        }
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        if (Character == nullptr || Character->ExternalControlActive ||
            Character->State == CharacterMovementState::ExternalControl ||
            Character->State == CharacterMovementState::Ragdoll) {
            continue;
        }
        const f32 Rad = Record.ActiveTuning.CapsuleRadiusM;
        const f32 HalfH = Record.AppliedCrouchShape ? Record.ActiveTuning.CrouchCapsuleHalfHeightM
                                                    : Record.ActiveTuning.StandingCapsuleHalfHeightM;
        const core::WorldPosition64 Bot = Record.LastPosition.Translated(core::Vec3{0.0f, Rad, 0.0f});
        const core::WorldPosition64 Top = Record.LastPosition.Translated(core::Vec3{0.0f, Rad + 2.0f * HalfH, 0.0f});

        if (Settings.DrawColliders) {
            const core::Vec4 Color =
                Character->IsGrounded ? core::Vec4{0.30f, 1.0f, 0.55f, 1.0f} : core::Vec4{1.0f, 0.65f, 0.20f, 1.0f};
            OutDebugDraw.AddWireSphere(Bot, Rad, Color, 10, true, 1);
            OutDebugDraw.AddWireSphere(Top, Rad, Color, 10, true, 1);
            OutDebugDraw.AddLine(Bot, Top, Color, true, 1);
        }
        if (Settings.DrawVelocities && glm::dot(Character->Velocity, Character->Velocity) > 0.01f) {
            const core::WorldPosition64 Mid = Record.LastPosition.Translated(core::Vec3{0.0f, Rad + HalfH, 0.0f});
            OutDebugDraw.AddLine(
                Mid,
                Mid.Translated(Character->Velocity * 0.25f),
                core::Vec4{1.0f, 0.40f, 0.15f, 1.0f},
                true,
                1
            );
        }
    }
}

nlohmann::json InspectCharacters(const JoltSimulationState& Sim, const world::World* OptionalWorld) {
    nlohmann::json Array = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        std::string_view StateString = core::EnumName(Record.CachedState);
        bool Grounded = Record.CachedGrounded;
        if (OptionalWorld != nullptr) {
            if (const auto* Character = OptionalWorld->TryGet<CharacterControllerComponent>(Record.Entity)) {
                StateString = core::EnumName(Character->State);
                Grounded = Character->IsGrounded;
            }
        }
        Array.push_back({
            {"entity_index", Record.Entity.Index},
            {"profile", Record.ProfileName},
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
    const auto Found = Sim.CharactersByEntity.find(Entity.Pack64());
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
    const u64 Key = Entity.Pack64();
    const core::Quat SafeRotation = SafeNormalizeQuat(Rotation);
    const auto Found = Sim.CharactersByEntity.find(Key);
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
    if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
        BodyIt->second.LastPosition = Position;
        BodyIt->second.LastRotation = SafeRotation;
    }
}

}  // namespace plana::physics

template class plana::world::ProfileTuningStore<plana::physics::CharacterTuningTraits>;
