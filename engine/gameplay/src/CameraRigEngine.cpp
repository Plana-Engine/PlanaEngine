#include "plana/gameplay/CameraRigEngine.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>
#include <vector>

#include "GameplayWriteKey.h"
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

// Places every enabled first-person camera at its target's eyes and turns it by the look input. Returns how many
// cameras were updated; OutMouseLockCount counts those with LockMouse.
[[nodiscard]] u32 StepFirstPersonCameras(
    world::World& TargetWorld,
    const CameraTuningStore& Tuning,
    const core::Vec2& LookDelta,
    const ResolvedAims& Aims,
    u32& OutMouseLockCount
) {
    u32 ActiveCount = 0;
    TargetWorld.MatchRuntimeComponents<FirstPersonCameraRuntimeComponent, FirstPersonCameraComponent>(GameplayWrite);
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
            // Same look convention as the spring arm (core::YawPitchForward): yaw 0 faces core::Axis::Forward, a
            // positive yaw turns left, positive pitch looks down.
            if (const CameraAimRequest* Aim = FindAim(Aims, CameraEntity)) {
                Look->YawDeg = core::WrapSigned(Aim->YawDeg);
                Look->PitchDeg = std::clamp(Aim->PitchDeg, Params.PitchMinDeg, Params.PitchMaxDeg);
            }
            if (glm::dot(LookDelta, LookDelta) > 1e-6f) {
                Look->YawDeg =
                    core::WrapSigned(Look->YawDeg - core::Degrees{LookDelta.x * Params.LookSensitivityDegPerUnit});
                Look->PitchDeg = std::clamp(
                    Look->PitchDeg + core::Degrees{LookDelta.y * Params.LookSensitivityDegPerUnit},
                    Params.PitchMinDeg,
                    Params.PitchMaxDeg
                );
            }

            const f32 YawRad = core::ToRadians(Look->YawDeg).Value;
            const f32 PitchRad = core::ToRadians(Look->PitchDeg).Value;
            const core::Vec3 LookDirection = core::YawPitchForward(YawRad, PitchRad);
            if (auto* Projection = TargetWorld.TryGet<world::ProjectionComponent>(CameraEntity)) {
                Projection->FovYDeg = Params.BaseFovDeg;
            }
            CameraTransform.Position = TargetTransform->Position.Translated(Rig.EyeOffsetM);
            CameraTransform.SetLookAt(CameraTransform.Position.Translated(LookDirection));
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
            .MarkRootOnly()
            .Field("Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field(
                "Target",
                &ThirdPersonCameraComponent::Target,
                core::FieldFlags::Default,
                "Uuid of the entity the camera follows"
            )
            .Field(
                "Focus",
                &ThirdPersonCameraComponent::Focus,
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
    const core::Vec2& LookDelta,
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
    TargetWorld.MatchRuntimeComponents<ThirdPersonCameraRuntimeComponent, ThirdPersonCameraComponent>(GameplayWrite);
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

            // Resolve active focus entity (defaults to the target unless game logic set Focus this tick).
            world::EntityId ActiveFocusEntity = TargetEntity;
            const world::TransformComponent* FocusTransform = TargetTransform;
            world::EntityId SecondaryIgnoreEntity{};
            if (const world::EntityId FocusEntity = TargetWorld.Resolve(Rig.Focus); FocusEntity.IsValid()) {
                if (const auto* OverrideTransform = TargetWorld.TryGet<world::TransformComponent>(FocusEntity)) {
                    ActiveFocusEntity = FocusEntity;
                    FocusTransform = OverrideTransform;
                    if (ActiveFocusEntity != TargetEntity) {
                        SecondaryIgnoreEntity = ActiveFocusEntity;
                    }
                }
            }

            // Read focus entity linear velocity generically from RigidBodyRuntime or CharacterControllerRuntime.
            core::Vec3 FocusVelocity{0.0f, 0.0f, 0.0f};
            if (const auto* BodyRun = TargetWorld.TryGet<physics::RigidBodyRuntimeComponent>(ActiveFocusEntity)) {
                FocusVelocity = BodyRun->LinearVelocityMps;
            } else if (
                const auto* FocusCharacter =
                    TargetWorld.TryGet<physics::CharacterControllerRuntimeComponent>(ActiveFocusEntity)
            ) {
                FocusVelocity = FocusCharacter->Velocity;
            }

            const f32 FocusSpeedMps = glm::length(FocusVelocity);
            const f32 FocusSpeedKmh = FocusSpeedMps * 3.6f;
            const core::Vec3 FocusHeading = FocusTransform->Rotation * core::Axis::Forward;
            const f32 FocusForwardSpeedKmh = glm::dot(FocusVelocity, FocusHeading) * 3.6f;

            // Optional chase auto-align behind moving focus entity after manual-look cooldown.
            if (Params.AutoAlignStrength > 0.0f && RigRun.ManualLookCooldownSec <= 0.0f &&
                FocusForwardSpeedKmh >= Params.AutoAlignMinSpeedKmh) {
                const core::Degrees DesiredYawDeg = core::ToDegrees(core::Radians{core::YawOf(FocusHeading)});
                const core::Degrees DeltaYaw = core::WrapSigned(DesiredYawDeg - RigRun.OrbitYawDeg);
                const f32 AlignAlpha = 1.0f - std::exp(-Params.AutoAlignStrength * SafeDeltaSec);
                RigRun.OrbitYawDeg = core::WrapSigned(RigRun.OrbitYawDeg + DeltaYaw * AlignAlpha);
            }

            const f32 YawRad = core::ToRadians(RigRun.OrbitYawDeg).Value;
            const f32 PitchRad = core::ToRadians(RigRun.OrbitPitchDeg).Value;

            const core::Vec3 RightHorizontal = core::YawRight(YawRad);
            const core::Vec3 PivotOffsetWorld = Params.PivotOffset + RightHorizontal * Params.ShoulderOffset.x +
                core::Vec3{0.0f, Params.ShoulderOffset.y, 0.0f} + FocusVelocity * Params.LookAheadPerMps;
            const core::WorldPosition64 PivotWorld = FocusTransform->Position.Translated(PivotOffsetWorld);

            const core::Vec3 LookDirection = core::YawPitchForward(YawRad, PitchRad);

            const f32 DesiredArmM = Params.ArmLengthM;
            f32 AllowedArmM = DesiredArmM;
            RigRun.WallOccluded = false;

            if (Physics.IsInitialized()) {
                physics::SphereSweepQuery Probe{};
                Probe.Start = PivotWorld;
                Probe.End = PivotWorld.Translated(-LookDirection * DesiredArmM);
                Probe.Radius = Params.ProbeSphereRadiusM;
                Probe.LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld);
                Probe.IgnoreEntity1 = TargetEntity;
                Probe.IgnoreEntity2 = SecondaryIgnoreEntity;

                const physics::SweepHit Hit = Physics.SweepSphereClosest(Probe);
                if (Hit.Hit) {
                    RigRun.WallOccluded = true;
                    AllowedArmM = std::max(
                        Params.MinWallClearanceDistanceM,
                        static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f
                    );
                }
            }

            if (AllowedArmM < RigRun.CurrentArmLengthM) {
                // Clamp immediately on wall impact so camera never clips inside geometry.
                RigRun.CurrentArmLengthM = AllowedArmM;
            } else {
                const f32 RecoverAlpha = 1.0f - std::exp(-Params.CollisionRecoverRate * SafeDeltaSec);
                RigRun.CurrentArmLengthM = glm::mix(RigRun.CurrentArmLengthM, AllowedArmM, RecoverAlpha);
            }

            const f32 SpeedRatio = (Params.MaxSpeedFovDeg > Params.BaseFovDeg + core::Degrees{0.01f})
                ? std::clamp(FocusSpeedKmh / Params.FovReferenceSpeedKmh, 0.0f, 1.0f)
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

    ActiveCount += StepFirstPersonCameras(TargetWorld, Tuning, LookDelta, Aims, MouseLockCount);
    LastActiveRigCount = ActiveCount;
    LastMouseLockRigCount = MouseLockCount;
    return ActiveCount > 0u;
}

nlohmann::json CameraRigEngine::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::gameplay::CameraRigEngine"},
        {"active_rigs", LastActiveRigCount},
        {"wants_mouse_lock", WantsMouseLock()},
        {"tuning", Tuning.Inspect()},
    };
}

}  // namespace plana::gameplay

template class plana::world::ProfileTuningStore<plana::gameplay::CameraTuningTraits>;
