#include "plana/gameplay/CameraRigEngine.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <utility>
#include <vector>

#include "GameplayWriteKey.h"
#include "plana/core/Json.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/ProfileTuningStoreImpl.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

[[nodiscard]] CameraTuningParams BlendCameraParams(
    const CameraTuningParams& From,
    const CameraTuningParams& To,
    f32 Alpha
) noexcept {
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    CameraTuningParams Out = To;
    Out.ArmLengthM = glm::mix(From.ArmLengthM, To.ArmLengthM, T);
    Out.PivotOffset = glm::mix(From.PivotOffset, To.PivotOffset, T);
    Out.ShoulderOffset = glm::mix(From.ShoulderOffset, To.ShoulderOffset, T);
    Out.LookAheadPerMps = glm::mix(From.LookAheadPerMps, To.LookAheadPerMps, T);
    Out.AutoAlignStrength = glm::mix(From.AutoAlignStrength, To.AutoAlignStrength, T);
    Out.AutoAlignMinSpeedKmh = glm::mix(From.AutoAlignMinSpeedKmh, To.AutoAlignMinSpeedKmh, T);
    Out.BaseFovDeg = core::Lerp(From.BaseFovDeg, To.BaseFovDeg, T);
    Out.MaxSpeedFovDeg = core::Lerp(From.MaxSpeedFovDeg, To.MaxSpeedFovDeg, T);
    Out.FovReferenceSpeedKmh = glm::mix(From.FovReferenceSpeedKmh, To.FovReferenceSpeedKmh, T);
    return Out;
}

// This tick's CameraAimRequests with their camera entity resolved.
using ResolvedAims = std::vector<std::pair<world::EntityId, CameraAimRequest>>;

// The last CameraAimRequest for Camera this tick, or nullptr.
[[nodiscard]] const CameraAimRequest* FindAim(const ResolvedAims& Aims, world::EntityId Camera) noexcept {
    const CameraAimRequest* Found = nullptr;
    for (const auto& [Entity, Aim] : Aims) {
        if (Entity == Camera) {
            Found = &Aim;
        }
    }
    return Found;
}

// The entity a spring arm orbits: ThirdPersonCamera.PivotOverride when set (and placed), else the target.
[[nodiscard]] world::EntityId ResolveOrbitPivot(
    const world::World& SourceWorld,
    const ThirdPersonCameraComponent& Rig,
    world::EntityId TargetEntity
) {
    const world::EntityId PivotEntity = SourceWorld.Resolve(Rig.PivotOverride);
    return PivotEntity.IsValid() && SourceWorld.TryGet<world::TransformComponent>(PivotEntity) != nullptr
        ? PivotEntity
        : TargetEntity;
}

// Where a spring arm along -LookDirection from PivotWorld may reach before StaticWorld geometry: DesiredArmM, or the
// sweep hit minus a small gap (at least MinWallClearanceDistanceM).
[[nodiscard]] f32 SweepAllowedArm(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& PivotWorld,
    const core::Vec3& LookDirection,
    const CameraTuningParams& Params,
    world::EntityId TargetEntity,
    world::EntityId SecondaryIgnoreEntity,
    bool& OutOccluded
) {
    const f32 DesiredArmM = Params.ArmLengthM;
    OutOccluded = false;
    if (!Physics.IsInitialized()) {
        return DesiredArmM;
    }
    physics::SphereSweepQuery Probe{};
    Probe.Start = PivotWorld;
    Probe.End = PivotWorld.Translated(-LookDirection * DesiredArmM);
    Probe.Radius = Params.ProbeSphereRadiusM;
    Probe.LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld);
    Probe.IgnoreEntity1 = TargetEntity;
    Probe.IgnoreEntity2 = SecondaryIgnoreEntity;
    const physics::SweepHit Hit = Physics.SweepSphereClosest(Probe);
    if (!Hit.Hit) {
        return DesiredArmM;
    }
    OutOccluded = true;
    return std::max(Params.MinWallClearanceDistanceM, static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f);
}

// This tick's look input of the player who steers Target (PlayerComponent.Controlled); zero when no player does, so a
// rig follows only its own player's mouse or stick.
[[nodiscard]] core::Vec2 PlayerLookDelta(
    const world::World& SourceWorld,
    const PlayerInputs& Inputs,
    world::EntityId Target
) {
    const world::EntityId PlayerEntity = FindControllingPlayer(SourceWorld, Target);
    const auto* const Player = SourceWorld.TryGet<PlayerComponent>(PlayerEntity);
    return Player != nullptr && Player->Slot < MaxPlayerSlots ? Inputs.Slots[Player->Slot].LookDelta
                                                              : core::Vec2{0.0f, 0.0f};
}

// True when this machine's player (slot 0, whose look the frame has not handed to a tick yet) steers Target.
[[nodiscard]] bool IsLocalPlayerTarget(const world::World& SourceWorld, world::EntityId Target) {
    const auto* const Player = SourceWorld.TryGet<PlayerComponent>(FindControllingPlayer(SourceWorld, Target));
    return Player != nullptr && Player->Slot == 0u;
}

// Turns a rig's look by LookDelta input units (a positive x turns right, a positive y looks down).
void TurnLook(
    core::Degrees& YawDeg,
    core::Degrees& PitchDeg,
    const core::Vec2& LookDelta,
    const CameraTuningParams& Params
) noexcept {
    if (glm::dot(LookDelta, LookDelta) <= 1e-6f) {
        return;
    }
    YawDeg = core::WrapSigned(YawDeg - core::Degrees{LookDelta.x * Params.LookSensitivityDegPerUnit});
    PitchDeg = std::clamp(
        PitchDeg + core::Degrees{LookDelta.y * Params.LookSensitivityDegPerUnit},
        Params.PitchMinDeg,
        Params.PitchMaxDeg
    );
}

// Same look convention as the spring arm (core::YawPitchForward): yaw 0 faces core::Axis::Forward, a positive yaw
// turns left, positive pitch looks down.
void AimFirstPersonCamera(world::TransformComponent& CameraTransform, core::Degrees YawDeg, core::Degrees PitchDeg) {
    const core::Vec3 LookDirection =
        core::YawPitchForward(core::ToRadians(YawDeg).Value, core::ToRadians(PitchDeg).Value);
    CameraTransform.SetLookAt(CameraTransform.Position.Translated(LookDirection));
}

// Places every enabled first-person camera at its target's eyes and turns it by the look input. Returns how many
// cameras were updated; OutMouseLockCount counts those with LockMouse.
[[nodiscard]] u32 StepFirstPersonCameras(
    world::World& TargetWorld,
    const CameraTuningStore& Tuning,
    const PlayerInputs& Inputs,
    const ResolvedAims& Aims,
    u32& OutMouseLockCount
) {
    u32 ActiveCount = 0;
    TargetWorld.MatchRuntimeComponents<FirstPersonCameraRuntimeComponent>(GameplayWrite);
    const world::World& ReadWorld = TargetWorld;
    TargetWorld.Each<world::TransformComponent, world::CameraComponent, FirstPersonCameraComponent>(
        [&](world::EntityId CameraEntity,
            world::TransformComponent& CameraTransform,
            const world::CameraComponent& /*Camera*/,
            const FirstPersonCameraComponent& Rig) {
            auto* const Look = TargetWorld.TryGet<FirstPersonCameraRuntimeComponent>(GameplayWrite, CameraEntity);
            if (!Rig.Enabled || Look == nullptr) {
                return;
            }
            if (!Look->HasStarted) {
                Look->YawDeg = Rig.StartYawDeg;
                Look->PitchDeg = Rig.StartPitchDeg;
                Look->HasStarted = true;
            }
            const world::EntityId TargetEntity = TargetWorld.Resolve(Rig.Target);
            if (!TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTransform = ReadWorld.TryGet<world::TransformComponent>(TargetEntity);
            if (TargetTransform == nullptr) {
                return;
            }
            ++ActiveCount;
            OutMouseLockCount += Rig.LockMouse ? 1u : 0u;
            const CameraTuningParams& Params = Tuning.GetProfile(Rig.TuningProfile);
            if (const CameraAimRequest* Aim = FindAim(Aims, CameraEntity)) {
                Look->YawDeg = core::WrapSigned(Aim->YawDeg);
                Look->PitchDeg = std::clamp(Aim->PitchDeg, Params.PitchMinDeg, Params.PitchMaxDeg);
            }
            TurnLook(Look->YawDeg, Look->PitchDeg, PlayerLookDelta(ReadWorld, Inputs, TargetEntity), Params);
            if (auto* Projection = TargetWorld.TryGet<world::ProjectionComponent>(CameraEntity)) {
                Projection->FovYDeg = Params.BaseFovDeg;
            }
            CameraTransform.Position = TargetTransform->Position.Translated(Rig.EyeOffsetM);
            AimFirstPersonCamera(CameraTransform, Look->YawDeg, Look->PitchDeg);
        }
    );
    return ActiveCount;
}

}  // namespace

const core::TypeDescriptor& CameraTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraTuningParams>(
            "CameraTuningParams",
            "Declarative 3rd-person spring-arm camera rig & speed-FOV profile."
        )
            .Field("ArmLengthM", &CameraTuningParams::ArmLengthM)
            .AtLeast(0.2)
            .Field("PivotOffset", &CameraTuningParams::PivotOffset)
            .Field("ShoulderOffset", &CameraTuningParams::ShoulderOffset)
            .Field("LookAheadPerMps", &CameraTuningParams::LookAheadPerMps)
            .Field("ProbeSphereRadiusM", &CameraTuningParams::ProbeSphereRadiusM)
            .AtLeast(0.02)
            .Field("MinWallClearanceDistanceM", &CameraTuningParams::MinWallClearanceDistanceM)
            .AtLeast(0.05)
            .Field("CollisionRecoverRate", &CameraTuningParams::CollisionRecoverRate)
            .Field("PitchMinDeg", &CameraTuningParams::PitchMinDeg)
            .Field("PitchMaxDeg", &CameraTuningParams::PitchMaxDeg)
            .Field("LookSensitivityDegPerUnit", &CameraTuningParams::LookSensitivityDegPerUnit)
            .Field("AutoAlignStrength", &CameraTuningParams::AutoAlignStrength)
            .Field("AutoAlignMinSpeedKmh", &CameraTuningParams::AutoAlignMinSpeedKmh)
            .Field("ManualLookCooldownSec", &CameraTuningParams::ManualLookCooldownSec)
            .Field("BaseFovDeg", &CameraTuningParams::BaseFovDeg)
            .Range(20.0, 130.0)
            .Field("MaxSpeedFovDeg", &CameraTuningParams::MaxSpeedFovDeg)
            .Range(20.0, 140.0)
            .Field("FovReferenceSpeedKmh", &CameraTuningParams::FovReferenceSpeedKmh)
            .AtLeast(1.0)
            .Field("FovBlendRate", &CameraTuningParams::FovBlendRate)
            .Field("ProfileBlendDurationSec", &CameraTuningParams::ProfileBlendDurationSec)
            .AtLeast(0.01)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "ThirdPersonCamera",
            "3rd-person spring-arm orbit & profile-blending chase camera controller."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field(
                "Target",
                &ThirdPersonCameraComponent::Target,
                core::FieldFlags::Default,
                "Uuid of the entity the camera follows"
            )
            .Field(
                "PivotOverride",
                &ThirdPersonCameraComponent::PivotOverride,
                TelemetryFlags,
                "Entity game logic points the camera at instead of the target (e.g. a moving platform the player "
                "rides); "
                "unset = the target"
            )
            .Field("TuningProfile", &ThirdPersonCameraComponent::TuningProfile)
            .Field("LockMouse", &ThirdPersonCameraComponent::LockMouse)
            .Field("StartYawDeg", &ThirdPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &ThirdPersonCameraComponent::StartPitchDeg)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraRuntimeComponent>(
            "ThirdPersonCameraRuntime",
            "Spring-arm length and profile blend the camera rig computed (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("OrbitYawDeg", &ThirdPersonCameraRuntimeComponent::OrbitYawDeg, TelemetryFlags)
            .Field("OrbitPitchDeg", &ThirdPersonCameraRuntimeComponent::OrbitPitchDeg, TelemetryFlags)
            .Field("CurrentArmLengthM", &ThirdPersonCameraRuntimeComponent::CurrentArmLengthM, TelemetryFlags)
            .Field("CurrentProfileBlend", &ThirdPersonCameraRuntimeComponent::CurrentProfileBlend, TelemetryFlags)
            .Field("ManualLookCooldownSec", &ThirdPersonCameraRuntimeComponent::ManualLookCooldownSec, TelemetryFlags)
            .Field("WallOccluded", &ThirdPersonCameraRuntimeComponent::WallOccluded, TelemetryFlags)
            .Build();
    return Descriptor;
}

bool CameraTuningTraits::Validate(const Params& Candidate, std::string& OutError) {
    // Single-field bounds are the .Range / .AtLeast declarations above; only relations between fields are here.
    if (Candidate.PitchMinDeg >= Candidate.PitchMaxDeg) {
        OutError = "pitch_min_deg must be below pitch_max_deg";
        return false;
    }
    if (Candidate.MaxSpeedFovDeg < Candidate.BaseFovDeg) {
        OutError = "max_speed_fov_deg must be at least base_fov_deg";
        return false;
    }
    return true;
}

const core::TypeDescriptor& FirstPersonCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FirstPersonCameraComponent>(
            "FirstPersonCamera",
            "First-person camera at the target character's eyes, turned by the look input."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &FirstPersonCameraComponent::Enabled)
            .Field(
                "Target",
                &FirstPersonCameraComponent::Target,
                core::FieldFlags::Default,
                "Uuid of the character the camera rides on"
            )
            .Field("TuningProfile", &FirstPersonCameraComponent::TuningProfile)
            .Field("LockMouse", &FirstPersonCameraComponent::LockMouse)
            .Field("EyeOffsetM", &FirstPersonCameraComponent::EyeOffsetM)
            .Field("StartYawDeg", &FirstPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &FirstPersonCameraComponent::StartPitchDeg)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FirstPersonCameraRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FirstPersonCameraRuntimeComponent>(
            "FirstPersonCameraRuntime",
            "Look direction the first-person rig computed (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("YawDeg", &FirstPersonCameraRuntimeComponent::YawDeg, TelemetryFlags)
            .Field("PitchDeg", &FirstPersonCameraRuntimeComponent::PitchDeg, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraAimRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraAimRequest>("CameraAimRequest", "Turns a camera rig to look along a yaw and pitch")
            .Field("Camera", &CameraAimRequest::Camera, core::FieldFlags::Default, "Uuid of the camera rig entity")
            .Field("YawDeg", &CameraAimRequest::YawDeg)
            .Field("PitchDeg", &CameraAimRequest::PitchDeg)
            .Build();
    return Descriptor;
}

void CameraRigEngine::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ThirdPersonCameraComponent>();
    TargetWorld.RegisterComponent<ThirdPersonCameraRuntimeComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraRuntimeComponent>();
    TargetWorld.RegisterRequest<CameraAimRequest>();
}

bool CameraRigEngine::Step(
    world::World& TargetWorld,
    const physics::PhysicsWorld& Physics,
    const PlayerInputs& Inputs,
    f32 DeltaSec
) {
    PLANA_PROFILE_SCOPE("CameraRigEngine::Step");
    const f32 SafeDeltaSec = std::max(0.0f, DeltaSec);
    u32 ActiveCount = 0;
    u32 MouseLockCount = 0;

    ResolvedAims Aims;
    for (const CameraAimRequest& Aim : TargetWorld.TakeRequests<CameraAimRequest>()) {
        Aims.emplace_back(TargetWorld.Resolve(Aim.Camera), Aim);
    }
    TargetWorld.MatchRuntimeComponents<ThirdPersonCameraRuntimeComponent>(GameplayWrite);
    TargetWorld.Each<world::TransformComponent, world::CameraComponent, ThirdPersonCameraComponent>(
        [&](world::EntityId CameraEntity,
            world::TransformComponent& CameraTransform,
            const world::CameraComponent& /*Camera*/,
            const ThirdPersonCameraComponent& Rig) {
            auto* const RigRunPtr = TargetWorld.TryGet<ThirdPersonCameraRuntimeComponent>(GameplayWrite, CameraEntity);
            if (!Rig.Enabled || RigRunPtr == nullptr) {
                return;
            }
            ThirdPersonCameraRuntimeComponent& RigRun = *RigRunPtr;
            const world::EntityId TargetEntity = TargetWorld.Resolve(Rig.Target);
            if (!TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTransform = TargetWorld.TryGet<world::TransformComponent>(TargetEntity);
            if (TargetTransform == nullptr) {
                return;
            }

            ++ActiveCount;
            MouseLockCount += Rig.LockMouse ? 1u : 0u;
            const CameraTuningParams& TargetParams = Tuning.GetProfile(Rig.TuningProfile);
            if (!RigRun.HasInitializedBlend) {
                RigRun.ActiveBlendTargetProfile = Rig.TuningProfile;
                RigRun.BlendStartParams = TargetParams;
                RigRun.CurrentProfileBlend = 1.0f;
                RigRun.CurrentArmLengthM = TargetParams.ArmLengthM;
                RigRun.OrbitYawDeg = Rig.StartYawDeg;
                RigRun.OrbitPitchDeg = Rig.StartPitchDeg;
                RigRun.HasInitializedBlend = true;
            } else if (RigRun.ActiveBlendTargetProfile != Rig.TuningProfile) {
                const CameraTuningParams& PreviousTarget = Tuning.GetProfile(RigRun.ActiveBlendTargetProfile);
                RigRun.BlendStartParams =
                    BlendCameraParams(RigRun.BlendStartParams, PreviousTarget, RigRun.CurrentProfileBlend);
                RigRun.ActiveBlendTargetProfile = Rig.TuningProfile;
                RigRun.CurrentProfileBlend = 0.0f;
            }

            if (RigRun.CurrentProfileBlend < 1.0f) {
                const f32 BlendRate = 1.0f / TargetParams.ProfileBlendDurationSec;
                RigRun.CurrentProfileBlend = std::min(1.0f, RigRun.CurrentProfileBlend + BlendRate * SafeDeltaSec);
            }
            const CameraTuningParams Params =
                BlendCameraParams(RigRun.BlendStartParams, TargetParams, RigRun.CurrentProfileBlend);

            if (const CameraAimRequest* Aim = FindAim(Aims, CameraEntity)) {
                RigRun.OrbitYawDeg = core::WrapSigned(Aim->YawDeg);
                RigRun.OrbitPitchDeg = std::clamp(Aim->PitchDeg, Params.PitchMinDeg, Params.PitchMaxDeg);
                RigRun.ManualLookCooldownSec = Params.ManualLookCooldownSec;
            }
            // Apply player orbit look delta (core::YawPitchForward: mouse right lowers the yaw).
            const core::Vec2 LookDelta = PlayerLookDelta(TargetWorld, Inputs, TargetEntity);
            if (glm::dot(LookDelta, LookDelta) > 1e-6f) {
                RigRun.OrbitYawDeg = core::WrapSigned(
                    RigRun.OrbitYawDeg - core::Degrees{LookDelta.x * Params.LookSensitivityDegPerUnit}
                );
                RigRun.OrbitPitchDeg = std::clamp(
                    RigRun.OrbitPitchDeg + core::Degrees{LookDelta.y * Params.LookSensitivityDegPerUnit},
                    Params.PitchMinDeg,
                    Params.PitchMaxDeg
                );
                RigRun.ManualLookCooldownSec = Params.ManualLookCooldownSec;
            } else {
                RigRun.ManualLookCooldownSec = std::max(0.0f, RigRun.ManualLookCooldownSec - SafeDeltaSec);
            }

            // Resolve the active pivot entity (defaults to the target unless game logic set PivotOverride this tick).
            const world::EntityId ActivePivotEntity = ResolveOrbitPivot(TargetWorld, Rig, TargetEntity);
            const world::TransformComponent* PivotTransform =
                TargetWorld.TryGet<world::TransformComponent>(ActivePivotEntity);
            const world::EntityId SecondaryIgnoreEntity =
                ActivePivotEntity != TargetEntity ? ActivePivotEntity : world::EntityId{};

            // Read the pivot entity linear velocity generically from RigidBodyRuntime or CharacterControllerRuntime.
            core::Vec3 PivotVelocity{0.0f, 0.0f, 0.0f};
            if (const auto* BodyRun = TargetWorld.TryGet<physics::RigidBodyRuntimeComponent>(ActivePivotEntity)) {
                PivotVelocity = BodyRun->LinearVelocityMps;
            } else if (
                const auto* PivotCharacter =
                    TargetWorld.TryGet<physics::CharacterControllerRuntimeComponent>(ActivePivotEntity)
            ) {
                PivotVelocity = PivotCharacter->VelocityMps;
            }

            const f32 PivotSpeedMps = glm::length(PivotVelocity);
            const f32 PivotSpeedKmh = PivotSpeedMps * 3.6f;
            const core::Vec3 PivotHeading = PivotTransform->Rotation * core::Axis::Forward;
            const f32 PivotForwardSpeedKmh = glm::dot(PivotVelocity, PivotHeading) * 3.6f;

            // Optional chase auto-align behind a moving pivot entity after manual-look cooldown.
            if (Params.AutoAlignStrength > 0.0f && RigRun.ManualLookCooldownSec <= 0.0f &&
                PivotForwardSpeedKmh >= Params.AutoAlignMinSpeedKmh) {
                const core::Degrees DesiredYawDeg = core::ToDegrees(core::Radians{core::YawOf(PivotHeading)});
                const core::Degrees DeltaYaw = core::WrapSigned(DesiredYawDeg - RigRun.OrbitYawDeg);
                const f32 AlignAlpha = 1.0f - std::exp(-Params.AutoAlignStrength * SafeDeltaSec);
                RigRun.OrbitYawDeg = core::WrapSigned(RigRun.OrbitYawDeg + DeltaYaw * AlignAlpha);
            }

            const f32 YawRad = core::ToRadians(RigRun.OrbitYawDeg).Value;
            const f32 PitchRad = core::ToRadians(RigRun.OrbitPitchDeg).Value;

            const core::Vec3 RightHorizontal = core::YawRight(YawRad);
            const core::Vec3 PivotOffsetWorld = Params.PivotOffset + RightHorizontal * Params.ShoulderOffset.x +
                core::Vec3{0.0f, Params.ShoulderOffset.y, 0.0f} + PivotVelocity * Params.LookAheadPerMps;
            const core::WorldPosition64 PivotWorld = PivotTransform->Position.Translated(PivotOffsetWorld);

            const core::Vec3 LookDirection = core::YawPitchForward(YawRad, PitchRad);

            const f32 AllowedArmM = SweepAllowedArm(
                Physics,
                PivotWorld,
                LookDirection,
                Params,
                TargetEntity,
                SecondaryIgnoreEntity,
                RigRun.WallOccluded
            );

            if (AllowedArmM < RigRun.CurrentArmLengthM) {
                // Clamp immediately on wall impact so camera never clips inside geometry.
                RigRun.CurrentArmLengthM = AllowedArmM;
            } else {
                const f32 RecoverAlpha = 1.0f - std::exp(-Params.CollisionRecoverRate * SafeDeltaSec);
                RigRun.CurrentArmLengthM = glm::mix(RigRun.CurrentArmLengthM, AllowedArmM, RecoverAlpha);
            }

            const f32 SpeedRatio = (Params.MaxSpeedFovDeg > Params.BaseFovDeg + core::Degrees{0.01f})
                ? std::clamp(PivotSpeedKmh / Params.FovReferenceSpeedKmh, 0.0f, 1.0f)
                : 0.0f;
            const core::Degrees TargetFovDeg = core::Lerp(Params.BaseFovDeg, Params.MaxSpeedFovDeg, SpeedRatio);
            // Zero dt (paused tick) keeps the current FOV instead of snapping to the target.
            const f32 FovAlpha = (SafeDeltaSec > 0.0f) ? (1.0f - std::exp(-Params.FovBlendRate * SafeDeltaSec)) : 0.0f;
            if (auto* Projection = TargetWorld.TryGet<world::ProjectionComponent>(CameraEntity)) {
                Projection->FovYDeg = core::Lerp(Projection->FovYDeg, TargetFovDeg, FovAlpha);
            }

            CameraTransform.Position = PivotWorld.Translated(-LookDirection * RigRun.CurrentArmLengthM);
            CameraTransform.SetLookAt(PivotWorld);
        }
    );

    ActiveCount += StepFirstPersonCameras(TargetWorld, Tuning, Inputs, Aims, MouseLockCount);
    LastActiveRigCount = ActiveCount;
    LastMouseLockRigCount = MouseLockCount;
    return ActiveCount > 0u;
}

std::optional<core::Quat> CameraRigEngine::ResolveFirstPersonLook(
    const world::World& SourceWorld,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta
) const {
    const auto* Rig = SourceWorld.TryGet<FirstPersonCameraComponent>(CameraEntity);
    const auto* Look = SourceWorld.TryGet<FirstPersonCameraRuntimeComponent>(CameraEntity);
    const auto* CameraTransform = SourceWorld.TryGet<world::TransformComponent>(CameraEntity);
    if (Rig == nullptr || !Rig->Enabled || Look == nullptr || !Look->HasStarted || CameraTransform == nullptr) {
        return std::nullopt;
    }
    core::Degrees YawDeg = Look->YawDeg;
    core::Degrees PitchDeg = Look->PitchDeg;
    if (IsLocalPlayerTarget(SourceWorld, SourceWorld.Resolve(Rig->Target))) {
        TurnLook(YawDeg, PitchDeg, PendingLookDelta, Tuning.GetProfile(Rig->TuningProfile));
    }
    world::TransformComponent Turned = *CameraTransform;
    AimFirstPersonCamera(Turned, YawDeg, PitchDeg);
    return Turned.Rotation;
}

std::optional<CameraRigView> CameraRigEngine::ResolveThirdPersonView(
    const world::World& SourceWorld,
    const physics::PhysicsWorld& Physics,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta,
    const core::DVec3& PivotDrawOffset
) const {
    const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(CameraEntity);
    const auto* RigRun = SourceWorld.TryGet<ThirdPersonCameraRuntimeComponent>(CameraEntity);
    const auto* CameraTransform = SourceWorld.TryGet<world::TransformComponent>(CameraEntity);
    // The rig places a camera in world space, so a camera under a parent (ChildOf) is left as the tick drew it.
    if (Rig == nullptr || !Rig->Enabled || RigRun == nullptr || !RigRun->HasInitializedBlend ||
        CameraTransform == nullptr || SourceWorld.TryGet<world::ChildOfComponent>(CameraEntity) != nullptr) {
        return std::nullopt;
    }
    const world::EntityId TargetEntity = SourceWorld.Resolve(Rig->Target);
    if (!TargetEntity.IsValid()) {
        return std::nullopt;
    }
    const world::EntityId PivotEntity = ResolveOrbitPivot(SourceWorld, *Rig, TargetEntity);
    const CameraTuningParams Params = BlendCameraParams(
        RigRun->BlendStartParams,
        Tuning.GetProfile(RigRun->ActiveBlendTargetProfile),
        RigRun->CurrentProfileBlend
    );

    // The pivot the tick's camera looks at, carried along with the pivot as drawn this frame.
    const f32 TickYawRad = core::ToRadians(RigRun->OrbitYawDeg).Value;
    const core::Vec3 TickDirection = core::YawPitchForward(TickYawRad, core::ToRadians(RigRun->OrbitPitchDeg).Value);
    core::Degrees YawDeg = RigRun->OrbitYawDeg;
    core::Degrees PitchDeg = RigRun->OrbitPitchDeg;
    if (IsLocalPlayerTarget(SourceWorld, TargetEntity)) {
        TurnLook(YawDeg, PitchDeg, PendingLookDelta, Params);
    }
    const f32 YawRad = core::ToRadians(YawDeg).Value;
    const core::Vec3 LookDirection = core::YawPitchForward(YawRad, core::ToRadians(PitchDeg).Value);
    const core::Vec3 ShoulderShift = (core::YawRight(YawRad) - core::YawRight(TickYawRad)) * Params.ShoulderOffset.x;
    const core::WorldPosition64 PivotWorld =
        CameraTransform->Position.Translated(TickDirection * RigRun->CurrentArmLengthM)
            .Translated(PivotDrawOffset)
            .Translated(ShoulderShift);

    // The arm never reaches past a wall in the turned direction, and otherwise keeps the tick's length (it grows back
    // after a wall only in ticks).
    bool Occluded = false;
    const f32 AllowedArmM = SweepAllowedArm(
        Physics,
        PivotWorld,
        LookDirection,
        Params,
        TargetEntity,
        PivotEntity != TargetEntity ? PivotEntity : world::EntityId{},
        Occluded
    );
    world::TransformComponent View = *CameraTransform;
    View.Position = PivotWorld.Translated(-LookDirection * std::min(RigRun->CurrentArmLengthM, AllowedArmM));
    View.SetLookAt(PivotWorld);
    return CameraRigView{.Position = View.Position, .Rotation = View.Rotation};
}

world::EntityId CameraRigEngine::FindThirdPersonPivot(
    const world::World& SourceWorld,
    world::EntityId CameraEntity
) const {
    const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(CameraEntity);
    if (Rig == nullptr) {
        return world::EntityId{};
    }
    const world::EntityId TargetEntity = SourceWorld.Resolve(Rig->Target);
    return TargetEntity.IsValid() ? ResolveOrbitPivot(SourceWorld, *Rig, TargetEntity) : world::EntityId{};
}

core::Json CameraRigEngine::Inspect() const {
    return core::Json{
        {"subsystem", "plana::gameplay::CameraRigEngine"},
        {"active_rigs", LastActiveRigCount},
        {"wants_mouse_lock", WantsMouseLock()},
        {"tuning", Tuning.Inspect()},
    };
}

}  // namespace plana::gameplay

template class plana::world::ProfileTuningStore<plana::gameplay::CameraTuningTraits>;
