#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/core/EnumNames.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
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

// Radius and HalfHeight come from CharacterTuningParams, whose declared ranges keep them above Jolt's minimum.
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

const core::TypeDescriptor& CharacterTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterTuningParams>(
            "CharacterTuningParams",
            "Declarative Jolt CharacterVirtual locomotion tuning."
        )
            .Field("CapsuleRadiusM", &CharacterTuningParams::CapsuleRadiusM)
            .Range(0.08, 2.0)
            .Step(0.01)
            .Field("StandingCapsuleHalfHeightM", &CharacterTuningParams::StandingCapsuleHalfHeightM)
            .Range(0.1, 3.0)
            .Step(0.01)
            .Field("CrouchCapsuleHalfHeightM", &CharacterTuningParams::CrouchCapsuleHalfHeightM)
            .Range(0.05, 3.0)
            .Step(0.01)
            .Field("CharacterMassKg", &CharacterTuningParams::CharacterMassKg)
            .AtLeast(5.0)
            .Step(1.0)
            .Field("MaxPushStrengthN", &CharacterTuningParams::MaxPushStrengthN)
            .AtLeast(10.0)
            .Step(10.0)
            .Field("WalkSpeedMps", &CharacterTuningParams::WalkSpeedMps)
            .AtLeast(0.1)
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
            .Range(15.0, 80.0)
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
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerComponent>(
            "CharacterController",
            "3rd-person Jolt CharacterVirtual locomotion controller."
        )
            .MarkRootOnly()
            .Field("Enabled", &CharacterControllerComponent::Enabled)
            .Field("PlayerControlled", &CharacterControllerComponent::PlayerControlled)
            .Field("TuningProfile", &CharacterControllerComponent::TuningProfile)
            .Field("MoveInput", &CharacterControllerComponent::MoveInput, CommandFlags)
            .Field("ReferenceYawRad", &CharacterControllerComponent::ReferenceYawRad, CommandFlags)
            .Field("SprintHeld", &CharacterControllerComponent::SprintHeld, CommandFlags)
            .Field("CrouchHeld", &CharacterControllerComponent::CrouchHeld, CommandFlags)
            .Field("ExternalControlActive", &CharacterControllerComponent::ExternalControlActive, CommandFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterRuntimeComponent>(
            "CharacterRuntime",
            "Character movement physics produced (runtime only, added by physics): state, velocity, ground, timers"
        )
            .MarkRuntimeOnly()
            .EnumField("State", &CharacterRuntimeComponent::State, TelemetryFlags)
            .Field("Velocity", &CharacterRuntimeComponent::Velocity, TelemetryFlags)
            .Field("HorizontalSpeedMps", &CharacterRuntimeComponent::HorizontalSpeedMps, TelemetryFlags)
            .Field("IsGrounded", &CharacterRuntimeComponent::IsGrounded, TelemetryFlags)
            .EnumField("GroundSurface", &CharacterRuntimeComponent::GroundSurface, TelemetryFlags)
            .Field("CoyoteTimerSec", &CharacterRuntimeComponent::CoyoteTimerSec, TelemetryFlags)
            .Field("JumpBufferTimerSec", &CharacterRuntimeComponent::JumpBufferTimerSec, TelemetryFlags)
            .Field("UsingCrouchShape", &CharacterRuntimeComponent::UsingCrouchShape, TelemetryFlags)
            .Field("BlockedVelocityMps", &CharacterRuntimeComponent::BlockedVelocityMps, TelemetryFlags)
            .Build();
    return Descriptor;
}

bool CharacterTuningTraits::Validate(const Params& Candidate, std::string& OutError) {
    // Single-field bounds are the .Range / .AtLeast declarations above; only relations between fields are checked here.
    if (Candidate.CrouchCapsuleHalfHeightM > Candidate.StandingCapsuleHalfHeightM) {
        OutError = "crouch_capsule_half_height_m must not exceed standing_capsule_half_height_m";
        return false;
    }
    if (Candidate.SprintSpeedMps < Candidate.WalkSpeedMps) {
        OutError = "sprint_speed_mps must be at least walk_speed_mps";
        return false;
    }
    if (Candidate.PerchRadiusM > Candidate.CapsuleRadiusM) {
        OutError = "perch_radius_m must not exceed capsule_radius_m";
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
    return core::ToRadians(Tuning.MaxSlopeAngleDeg).Value;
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

    std::as_const(TargetWorld)
        .EachDeterministic<world::TransformComponent, CharacterControllerComponent, CharacterRuntimeComponent>(
            [&](world::EntityId Entity,
                const world::TransformComponent& Transform,
                const CharacterControllerComponent& Character,
                const CharacterRuntimeComponent& CharacterRun) {
                if (!Character.Enabled) {
                    return;
                }
                const u64 Key = Entity.Pack64();
                if (Sim.VehiclesByEntity.contains(Key)) {
                    PLANA_LOG_WARN(
                        Physics,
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
                    Record->CachedState = CharacterRun.State;
                    Record->CachedGrounded = CharacterRun.IsGrounded;

                    // A rebuilt record resumes from the carried component state (stance, velocity).
                    Record->AppliedCrouchShape = CharacterRun.UsingCrouchShape;
                    const JPH::RefConst<JPH::Shape> InitialShape =
                        Record->AppliedCrouchShape ? Record->CrouchingShape : Record->StandingShape;

                    JPH::CharacterVirtualSettings CharacterSettings;
                    CharacterSettings.mID = JPH::CharacterID(Sim.NextCharacterId++);
                    CharacterSettings.mShape = InitialShape;
                    const bool InitiallyActive = !Character.ExternalControlActive &&
                        (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                        (CharacterRun.State != CharacterMovementState::Ragdoll);
                    CharacterSettings.mInnerBodyShape = InitiallyActive ? InitialShape : Sim.EmptyCharacterShape;
                    CharacterSettings.mInnerBodyLayer = ToObjectLayer(PhysicsLayer::Character);
                    CharacterSettings.mMass = Tuning.CharacterMassKg;
                    CharacterSettings.mMaxStrength = Tuning.MaxPushStrengthN;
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
                        Record->Character->SetLinearVelocity(ToJoltVec3(CharacterRun.Velocity));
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
                        !Character.ExternalControlActive &&
                            (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                            (CharacterRun.State != CharacterMovementState::Ragdoll)
                    );
                    Sim.CharactersByEntity.emplace(Key, std::move(Record));
                    return;
                }

                TrackedCharacterRecord& Record = *ExistingIt->second;
                Record.CachedState = CharacterRun.State;
                Record.CachedGrounded = CharacterRun.IsGrounded;

                const bool ActiveInPhysics = !Character.ExternalControlActive &&
                    (CharacterRun.State != CharacterMovementState::ExternalControl) &&
                    (CharacterRun.State != CharacterMovementState::Ragdoll);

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
                        Record.Character->SetMass(Tuning.CharacterMassKg);
                        Record.Character->SetMaxStrength(Tuning.MaxPushStrengthN);
                        Record.Character->SetMaxSlopeAngle(MaxSlopeAngleRad(Tuning));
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
    // This step's jumps and animation motion, per entity (several in one tick add up). Taken first so a character
    // that is disabled, ragdolling or externally controlled simply drops them.
    std::unordered_set<u64> Jumps;
    for (const CharacterJumpRequest& Jump : TargetWorld.TakeRequests<CharacterJumpRequest>()) {
        Jumps.insert(TargetWorld.Resolve(Jump.Target).Pack64());
    }
    std::unordered_map<u64, CharacterRootMotionRequest> RootMotions;
    for (const CharacterRootMotionRequest& Motion : TargetWorld.TakeRequests<CharacterRootMotionRequest>()) {
        CharacterRootMotionRequest& Sum = RootMotions[TargetWorld.Resolve(Motion.Target).Pack64()];
        Sum.WorldDeltaM += Motion.WorldDeltaM;
        Sum.YawDeltaRad += Motion.YawDeltaRad;
    }
    std::unordered_map<u64, f32> Turns;
    for (const CharacterAnimationTurnRequest& Turn : TargetWorld.TakeRequests<CharacterAnimationTurnRequest>()) {
        Turns[TargetWorld.Resolve(Turn.Target).Pack64()] += Turn.YawDeltaRad;
    }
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
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        auto* CharacterRun =
            RuntimeOf<CharacterRuntimeComponent, CharacterControllerComponent>(TargetWorld, Record.Entity);
        if (Character == nullptr || CharacterRun == nullptr || !Character->Enabled || Record.Character == nullptr) {
            continue;
        }

        const CharacterTuningParams& Tuning = Record.ActiveTuning;

        // 0. Active Jolt Ragdoll owns entity collision & transform; keep CharacterVirtual dormant.
        if (CharacterRun->State == CharacterMovementState::Ragdoll) {
            CharacterRun->HorizontalSpeedMps = 0.0f;
            CharacterRun->IsGrounded = false;
            SyncCharacterPresence(Sim, Record, false);
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
            }
            Record.CachedState = CharacterRun->State;
            Record.CachedGrounded = false;
            continue;
        }

        // 0b. RecoveringFromRagdoll stand-up window (suppresses player input until get-up
        // finishes).
        const bool IsRecoveringRagdoll = (CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll);
        if (IsRecoveringRagdoll) {
            CharacterRun->StateTimerSec += DeltaSec;
            const f32 RecoverDuration = std::max(0.05f, CharacterRun->RecoveryDurationSec);
            if (CharacterRun->StateTimerSec >= RecoverDuration) {
                CharacterRun->State = CharacterMovementState::Grounded;
                CharacterRun->StateTimerSec = 0.0f;
                if (auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(PhysicsWrite, Record.Entity)) {
                    if (RagdollRun->IsRecovering()) {
                        RagdollRun->State = RagdollState::Inactive;
                    }
                }
            }
        }

        // 1. External gameplay ownership (mounting, cutscenes, ladders, etc.): suspend
        // CharacterVirtual stepping and mirror ECS transform into the dormant virtual character.
        if (Character->ExternalControlActive) {
            CharacterRun->State = CharacterMovementState::ExternalControl;
            CharacterRun->HorizontalSpeedMps = 0.0f;
            CharacterRun->IsGrounded = false;
            SyncCharacterPresence(Sim, Record, false);
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
            }
            Record.CachedState = CharacterRun->State;
            Record.CachedGrounded = false;
            continue;
        }
        if (CharacterRun->State == CharacterMovementState::ExternalControl) {
            CharacterRun->State = CharacterMovementState::Grounded;
            CharacterRun->StateTimerSec = 0.0f;
            if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
                Record.LastPosition = Transform->Position;
                Record.LastRotation = SafeNormalizeQuat(Transform->Rotation);
                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
            }
        }

        // 2. On-Foot JPH::CharacterVirtual locomotion, stance, coyote/jump, and stair climb.
        SyncCharacterPresence(Sim, Record, true);
        const QueryBodyExclusionFilter
            BodyFilter(Record.Character->GetInnerBodyID(), JPH::BodyID{}, true, &Sim.JoltSystem.GetBodyLockInterface());

        // Camera-relative XZ movement basis (+Z forward at Yaw=0, -X screen-right in RH +Y up).
        const f32 ReferenceYaw = Character->ReferenceYawRad.Value;
        const core::Vec3 ForwardBasis = core::YawForward(ReferenceYaw);
        const core::Vec3 RightBasis = core::YawRight(ReferenceYaw);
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
            CharacterRun->CoyoteTimerSec = Tuning.CoyoteTimeSec;
        } else {
            CharacterRun->CoyoteTimerSec = std::max(0.0f, CharacterRun->CoyoteTimerSec - DeltaSec);
        }

        // A jump sent while getting up from a ragdoll is ignored.
        if (Jumps.contains(Key) && !IsRecoveringRagdoll) {
            CharacterRun->JumpBufferTimerSec = Tuning.JumpBufferTimeSec;
        } else {
            CharacterRun->JumpBufferTimerSec = std::max(0.0f, CharacterRun->JumpBufferTimerSec - DeltaSec);
        }

        // Stance shape switch (Standing <-> Crouching) with overhead clearance check on stand-up.
        const bool WantsCrouch = Character->CrouchHeld && OnSupportedGround;
        if (WantsCrouch != CharacterRun->UsingCrouchShape) {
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
                CharacterRun->UsingCrouchShape = WantsCrouch;
                SyncCharacterPresence(Sim, Record, true);
            }
        }

        f32 TargetSpeed = Tuning.WalkSpeedMps;
        if (CharacterRun->UsingCrouchShape) {
            TargetSpeed = Tuning.CrouchSpeedMps;
        } else if (Character->SprintHeld) {
            TargetSpeed = Tuning.SprintSpeedMps;
        }

        bool UsedRootMotionStep = false;
        const auto Turn = Turns.find(Key);
        const bool HasAnimationTurn = Turn != Turns.end();
        core::Vec3 DesiredHorizontalVelocity =
            (HasAnimationTurn
                 ? MoveDirectionFollowingFacing(MoveDirection, Record.LastRotation, Tuning.TurnFollowsAnimationBlend)
                 : MoveDirection) *
            (TargetSpeed * ClampedMagnitude);
        if (const auto Motion = RootMotions.find(Key); Motion != RootMotions.end() && DeltaSec > 1e-5f) {
            if (std::abs(Motion->second.YawDeltaRad) > 1e-6f) {
                const core::Quat YawDelta = glm::angleAxis(Motion->second.YawDeltaRad, core::Vec3{0.0f, 1.0f, 0.0f});
                Record.LastRotation = SafeNormalizeQuat(YawDelta * Record.LastRotation);
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
            }
            DesiredHorizontalVelocity = core::Vec3{
                Motion->second.WorldDeltaM.x / DeltaSec,
                0.0f,
                Motion->second.WorldDeltaM.z / DeltaSec,
            };
            UsedRootMotionStep = true;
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
        if (CharacterRun->JumpBufferTimerSec > 0.0f && CharacterRun->CoyoteTimerSec > 0.0f &&
            !CharacterRun->UsingCrouchShape) {
            NextVerticalVelocity = GroundVelocity.y + Tuning.JumpVelocityMps;
            CharacterRun->JumpBufferTimerSec = 0.0f;
            CharacterRun->CoyoteTimerSec = 0.0f;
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
            const f32 RemainingRad = core::YawOf(LocalTarget);
            const f32 OwnStepRad =
                core::FacingTurnStepRad(RemainingRad, glm::radians(Tuning.TurnSpeedDegPerSec), DeltaSec);
            const f32 StepRad = HasAnimationTurn
                ? FacingStepFollowingAnimation(RemainingRad, OwnStepRad, Turn->second, Tuning.TurnFollowsAnimationBlend)
                : OwnStepRad;
            Record.LastRotation = SafeNormalizeQuat(glm::angleAxis(StepRad, core::Vec3{0.0f, 1.0f, 0.0f}) * Rotation);
            Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
        }
        Record.LastPosition = FromJoltRVec3(Record.Character->GetPosition());

        const bool PostGrounded = IsStandingOnGround(*Record.Character) &&
            !IsPerchedOnEdge(Sim, *Record.Character, Tuning, MoveDirection, ObjectFilter, BodyFilter);
        const core::Vec3 SolvedVelocity = FromJoltVec3(Record.Character->GetLinearVelocity());
        CharacterRun->Velocity = SolvedVelocity;
        CharacterRun->HorizontalSpeedMps =
            std::sqrt(SolvedVelocity.x * SolvedVelocity.x + SolvedVelocity.z * SolvedVelocity.z);
        if (DeltaSec > 0.0f) {
            constexpr f32 HalfLifeSec = 0.05f;
            core::Vec3 BlockedMps =
                SolvedVelocity - core::Vec3{Record.LastPosition.OffsetFrom(StartPosition)} / DeltaSec;
            BlockedMps.y = 0.0f;
            CharacterRun->BlockedVelocityMps =
                glm::mix(BlockedMps, CharacterRun->BlockedVelocityMps, std::exp2(-DeltaSec / HalfLifeSec));
        }
        CharacterRun->IsGrounded = PostGrounded;
        CharacterRun->GroundSurface =
            PostGrounded ? ExtractMaterialSurface(Record.Character->GetGroundMaterial()) : SurfaceType::Default;

        if (CharacterRun->State != CharacterMovementState::RecoveringFromRagdoll) {
            if (DidJump || (!PostGrounded && SolvedVelocity.y > 0.25f)) {
                CharacterRun->State = CharacterMovementState::Jumping;
            } else if (!PostGrounded) {
                CharacterRun->State = CharacterMovementState::Falling;
            } else if (CharacterRun->UsingCrouchShape) {
                CharacterRun->State = CharacterMovementState::Crouching;
            } else {
                CharacterRun->State = CharacterMovementState::Grounded;
            }
        }
        Record.CachedState = CharacterRun->State;
        Record.CachedGrounded = CharacterRun->IsGrounded;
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
        const auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        const auto* CharacterRun = std::as_const(TargetWorld).TryGet<CharacterRuntimeComponent>(Record.Entity);
        if (Character != nullptr && CharacterRun != nullptr) {
            if (CharacterRun->State == CharacterMovementState::Ragdoll ||
                CharacterRun->State == CharacterMovementState::ExternalControl || Character->ExternalControlActive) {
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
        const auto* CharacterRun = std::as_const(TargetWorld).TryGet<CharacterRuntimeComponent>(Record.Entity);
        if (Character == nullptr || CharacterRun == nullptr || Character->ExternalControlActive ||
            CharacterRun->State == CharacterMovementState::ExternalControl ||
            CharacterRun->State == CharacterMovementState::Ragdoll) {
            continue;
        }
        const f32 Rad = Record.ActiveTuning.CapsuleRadiusM;
        const f32 HalfH = Record.AppliedCrouchShape ? Record.ActiveTuning.CrouchCapsuleHalfHeightM
                                                    : Record.ActiveTuning.StandingCapsuleHalfHeightM;
        const core::WorldPosition64 Bot = Record.LastPosition.Translated(core::Vec3{0.0f, Rad, 0.0f});
        const core::WorldPosition64 Top = Record.LastPosition.Translated(core::Vec3{0.0f, Rad + 2.0f * HalfH, 0.0f});

        if (Settings.DrawColliders) {
            const core::Vec4 Color =
                CharacterRun->IsGrounded ? core::Vec4{0.30f, 1.0f, 0.55f, 1.0f} : core::Vec4{1.0f, 0.65f, 0.20f, 1.0f};
            OutDebugDraw.AddWireSphere(Bot, Rad, Color, 10, true, 1);
            OutDebugDraw.AddWireSphere(Top, Rad, Color, 10, true, 1);
            OutDebugDraw.AddLine(Bot, Top, Color, true, 1);
        }
        if (Settings.DrawVelocities && glm::dot(CharacterRun->Velocity, CharacterRun->Velocity) > 0.01f) {
            const core::WorldPosition64 Mid = Record.LastPosition.Translated(core::Vec3{0.0f, Rad + HalfH, 0.0f});
            OutDebugDraw.AddLine(
                Mid,
                Mid.Translated(CharacterRun->Velocity * 0.25f),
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
            if (const auto* CharacterRun = OptionalWorld->TryGet<CharacterRuntimeComponent>(Record.Entity)) {
                StateString = core::EnumName(CharacterRun->State);
                Grounded = CharacterRun->IsGrounded;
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
