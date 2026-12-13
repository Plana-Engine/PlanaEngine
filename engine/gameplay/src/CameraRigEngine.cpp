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
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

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
template <typename SourceType>
[[nodiscard]] world::EntityId ResolveOrbitPivot(
    const SourceType& SourceWorld,
    const ThirdPersonCameraComponent& Rig,
    world::EntityId TargetEntity
) {
    const world::EntityId PivotEntity = SourceWorld.Resolve(Rig.PivotOverride);
    return PivotEntity.IsValid() && SourceWorld.template TryGet<world::TransformComponent>(PivotEntity) != nullptr
        ? PivotEntity
        : TargetEntity;
}

// Where a spring arm along -LookDirection from PivotWorld may reach before StaticWorld geometry: DesiredArmM, or the
// sweep hit minus a small gap (at least MinWallClearanceDistanceM).
[[nodiscard]] f32 SweepAllowedArm(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& PivotWorld,
    const core::Vec3& LookDirection,
    const ThirdPersonCameraComponent& Rig,
    world::EntityId TargetEntity,
    world::EntityId SecondaryIgnoreEntity,
    bool& OutOccluded
) {
    const f32 DesiredArmM = Rig.ArmLengthM;
    OutOccluded = false;
    if (!Physics.IsInitialized()) {
        return DesiredArmM;
    }
    physics::SphereSweepQuery Probe{};
    Probe.Start = PivotWorld;
    Probe.End = PivotWorld.Translated(-LookDirection * DesiredArmM);
    Probe.Radius = Rig.ProbeSphereRadiusM;
    Probe.LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld);
    Probe.IgnoreEntity1 = TargetEntity;
    Probe.IgnoreEntity2 = SecondaryIgnoreEntity;
    const physics::SweepHit Hit = Physics.SweepSphereClosest(Probe);
    if (!Hit.Hit) {
        return DesiredArmM;
    }
    OutOccluded = true;
    return std::max(Rig.MinWallClearanceDistanceM, static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f);
}

// This tick's look input of the player who steers Target (PlayerComponent.Controlled); zero when no player does, so a
// rig follows only its own player's mouse or stick, and on a paused tick, so a pause menu does not turn the camera.
template <typename SourceType>
[[nodiscard]] core::Vec2 PlayerLookDelta(
    const SourceType& SourceWorld,
    const PlayerInputs& Inputs,
    world::EntityId Target
) {
    if (SourceWorld.template GetResource<world::FixedTime>().IsPaused()) {
        return core::Vec2{0.0f, 0.0f};
    }
    const world::EntityId PlayerEntity = FindControllingPlayer(SourceWorld, Target);
    const auto* const Player = SourceWorld.template TryGet<PlayerComponent>(PlayerEntity);
    return Player != nullptr && Player->Slot < MaxPlayerSlots ? Inputs.Slots[Player->Slot].LookDelta
                                                              : core::Vec2{0.0f, 0.0f};
}

// True when this machine's player (slot 0, whose look the frame has not handed to a tick yet) steers Target.
template <typename SourceType>
[[nodiscard]] bool IsLocalPlayerTarget(const SourceType& SourceWorld, world::EntityId Target) {
    const auto* const Player = SourceWorld.template TryGet<PlayerComponent>(FindControllingPlayer(SourceWorld, Target));
    return Player != nullptr && Player->Slot == 0u;
}

// Turns a rig's look by LookDelta input units (a positive x turns right, a positive y looks down); Rig is either rig
// component (ThirdPersonCameraComponent, FirstPersonCameraComponent).
template <typename RigComponent>
void TurnLook(
    core::Degrees& YawDeg,
    core::Degrees& PitchDeg,
    const core::Vec2& LookDelta,
    const RigComponent& Rig
) noexcept {
    if (glm::dot(LookDelta, LookDelta) <= 1e-6f) {
        return;
    }
    YawDeg = core::WrapSigned(YawDeg - core::Degrees{LookDelta.x * Rig.LookSensitivityDegPerUnit});
    PitchDeg = std::clamp(
        PitchDeg + core::Degrees{LookDelta.y * Rig.LookSensitivityDegPerUnit},
        Rig.PitchMinDeg,
        Rig.PitchMaxDeg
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
    CameraRigStepWorld& TargetWorld,
    const PlayerInputs& Inputs,
    const ResolvedAims& Aims,
    u32& OutMouseLockCount
) {
    u32 ActiveCount = 0;
    const CameraRigStepWorld& ReadWorld = TargetWorld;
    TargetWorld.Each<world::TransformComponent, world::CameraComponent, FirstPersonCameraComponent>(
        [&](world::EntityId CameraEntity,
            world::TransformComponent& CameraTransform,
            const world::CameraComponent& /*Camera*/,
            const FirstPersonCameraComponent& Rig) {
            auto* const Look = TargetWorld.TryGet<FirstPersonCameraRuntimeComponent>(CameraEntity);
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
            // Another character to ride on (a respawn): the look starts over and the camera jumps there at once.
            if (Look->Followed.Id != ReadWorld.GetUuid(TargetEntity)) {
                if (Look->Followed.IsSet()) {
                    Look->YawDeg = Rig.StartYawDeg;
                    Look->PitchDeg = Rig.StartPitchDeg;
                    CameraTransform.MarkTeleported();
                }
                Look->Followed = ReadWorld.MakeRef(TargetEntity);
            }
            ++ActiveCount;
            OutMouseLockCount += Rig.LockMouse ? 1u : 0u;
            if (const CameraAimRequest* Aim = FindAim(Aims, CameraEntity)) {
                Look->YawDeg = core::WrapSigned(Aim->YawDeg);
                Look->PitchDeg = std::clamp(Aim->PitchDeg, Rig.PitchMinDeg, Rig.PitchMaxDeg);
            }
            TurnLook(Look->YawDeg, Look->PitchDeg, PlayerLookDelta(ReadWorld, Inputs, TargetEntity), Rig);
            if (auto* Projection = TargetWorld.TryGet<world::ProjectionComponent>(CameraEntity)) {
                Projection->FovYDeg = Rig.FovDeg;
            }
            CameraTransform.Position = TargetTransform->Position.Translated(Rig.EyeOffsetM);
            AimFirstPersonCamera(CameraTransform, Look->YawDeg, Look->PitchDeg);
        }
    );
    return ActiveCount;
}

}  // namespace

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "ThirdPersonCamera",
            "3rd-person spring-arm orbit camera controller with wall avoidance."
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
            .Field("LockMouse", &ThirdPersonCameraComponent::LockMouse)
            .Field("StartYawDeg", &ThirdPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &ThirdPersonCameraComponent::StartPitchDeg)
            .Field("ArmLengthM", &ThirdPersonCameraComponent::ArmLengthM)
            .AtLeast(0.2)
            .Field("PivotOffsetM", &ThirdPersonCameraComponent::PivotOffsetM)
            .Field("ShoulderOffsetM", &ThirdPersonCameraComponent::ShoulderOffsetM)
            .Field("ProbeSphereRadiusM", &ThirdPersonCameraComponent::ProbeSphereRadiusM)
            .AtLeast(0.02)
            .Field("MinWallClearanceDistanceM", &ThirdPersonCameraComponent::MinWallClearanceDistanceM)
            .AtLeast(0.05)
            .Field("CollisionRecoverRatePerSec", &ThirdPersonCameraComponent::CollisionRecoverRatePerSec)
            .AtLeast(0.0)
            .Field("PitchMinDeg", &ThirdPersonCameraComponent::PitchMinDeg)
            .Range(-90.0, 0.0)
            .Field("PitchMaxDeg", &ThirdPersonCameraComponent::PitchMaxDeg)
            .Range(0.0, 90.0)
            .Field("LookSensitivityDegPerUnit", &ThirdPersonCameraComponent::LookSensitivityDegPerUnit)
            .AtLeast(0.0)
            .Field("FovDeg", &ThirdPersonCameraComponent::FovDeg)
            .Range(20.0, 130.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraRuntimeComponent>(
            "ThirdPersonCameraRuntime",
            "Look direction and spring-arm length the camera rig computed (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("OrbitYawDeg", &ThirdPersonCameraRuntimeComponent::OrbitYawDeg, TelemetryFlags)
            .Field("OrbitPitchDeg", &ThirdPersonCameraRuntimeComponent::OrbitPitchDeg, TelemetryFlags)
            .Field("CurrentArmLengthM", &ThirdPersonCameraRuntimeComponent::CurrentArmLengthM, TelemetryFlags)
            .Field("WallOccluded", &ThirdPersonCameraRuntimeComponent::WallOccluded, TelemetryFlags)
            .Field("Followed", &ThirdPersonCameraRuntimeComponent::Followed, TelemetryFlags)
            .Build();
    return Descriptor;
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
            .Field("LockMouse", &FirstPersonCameraComponent::LockMouse)
            .Field("EyeOffsetM", &FirstPersonCameraComponent::EyeOffsetM)
            .Field("StartYawDeg", &FirstPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &FirstPersonCameraComponent::StartPitchDeg)
            .Field("PitchMinDeg", &FirstPersonCameraComponent::PitchMinDeg)
            .Range(-90.0, 0.0)
            .Field("PitchMaxDeg", &FirstPersonCameraComponent::PitchMaxDeg)
            .Range(0.0, 90.0)
            .Field("LookSensitivityDegPerUnit", &FirstPersonCameraComponent::LookSensitivityDegPerUnit)
            .AtLeast(0.0)
            .Field("FovDeg", &FirstPersonCameraComponent::FovDeg)
            .Range(20.0, 130.0)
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
            .Field("Followed", &FirstPersonCameraRuntimeComponent::Followed, TelemetryFlags)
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

bool CameraRigEngine::Step(CameraRigStepWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("CameraRigEngine::Step");
    const physics::PhysicsWorld& Physics = TargetWorld.GetResource<physics::PhysicsWorld>();
    const PlayerInputs& Inputs = TargetWorld.GetResource<PlayerInputs>();
    const f32 SafeDeltaSec = std::max(0.0f, static_cast<f32>(TargetWorld.GetResource<world::FixedTime>().DeltaSec));
    u32 ActiveCount = 0;
    u32 MouseLockCount = 0;

    ResolvedAims Aims;
    for (const CameraAimRequest& Aim : TargetWorld.TakeRequests<CameraAimRequest>()) {
        Aims.emplace_back(TargetWorld.Resolve(Aim.Camera), Aim);
    }
    TargetWorld.Each<world::TransformComponent, world::CameraComponent, ThirdPersonCameraComponent>(
        [&](world::EntityId CameraEntity,
            world::TransformComponent& CameraTransform,
            const world::CameraComponent& /*Camera*/,
            const ThirdPersonCameraComponent& Rig) {
            auto* const RigRunPtr = TargetWorld.TryGet<ThirdPersonCameraRuntimeComponent>(CameraEntity);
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
            // Another entity to follow (a respawn): the rig starts over as on its first tick and the camera jumps
            // there.
            if (RigRun.Followed.Id != TargetWorld.GetUuid(TargetEntity)) {
                if (RigRun.Followed.IsSet()) {
                    RigRun.HasStarted = false;
                    CameraTransform.MarkTeleported();
                }
                RigRun.Followed = TargetWorld.MakeRef(TargetEntity);
            }

            ++ActiveCount;
            MouseLockCount += Rig.LockMouse ? 1u : 0u;
            if (!RigRun.HasStarted) {
                RigRun.CurrentArmLengthM = Rig.ArmLengthM;
                RigRun.OrbitYawDeg = Rig.StartYawDeg;
                RigRun.OrbitPitchDeg = Rig.StartPitchDeg;
                RigRun.HasStarted = true;
            }

            if (const CameraAimRequest* Aim = FindAim(Aims, CameraEntity)) {
                RigRun.OrbitYawDeg = core::WrapSigned(Aim->YawDeg);
                RigRun.OrbitPitchDeg = std::clamp(Aim->PitchDeg, Rig.PitchMinDeg, Rig.PitchMaxDeg);
            }
            TurnLook(RigRun.OrbitYawDeg, RigRun.OrbitPitchDeg, PlayerLookDelta(TargetWorld, Inputs, TargetEntity), Rig);

            // Resolve the active pivot entity (defaults to the target unless game logic set PivotOverride this tick).
            const world::EntityId ActivePivotEntity = ResolveOrbitPivot(TargetWorld, Rig, TargetEntity);
            const world::TransformComponent* PivotTransform =
                TargetWorld.TryGet<world::TransformComponent>(ActivePivotEntity);
            const world::EntityId SecondaryIgnoreEntity =
                ActivePivotEntity != TargetEntity ? ActivePivotEntity : world::EntityId{};

            const f32 YawRad = core::ToRadians(RigRun.OrbitYawDeg).Value;
            const f32 PitchRad = core::ToRadians(RigRun.OrbitPitchDeg).Value;

            const core::Vec3 RightHorizontal = core::YawRight(YawRad);
            const core::Vec3 PivotOffsetWorld = Rig.PivotOffsetM + RightHorizontal * Rig.ShoulderOffsetM.x +
                core::Vec3{0.0f, Rig.ShoulderOffsetM.y, 0.0f};
            const core::WorldPosition64 PivotWorld = PivotTransform->Position.Translated(PivotOffsetWorld);

            const core::Vec3 LookDirection = core::YawPitchForward(YawRad, PitchRad);

            const f32 AllowedArmM = SweepAllowedArm(
                Physics,
                PivotWorld,
                LookDirection,
                Rig,
                TargetEntity,
                SecondaryIgnoreEntity,
                RigRun.WallOccluded
            );

            if (AllowedArmM < RigRun.CurrentArmLengthM) {
                // Clamp immediately on wall impact so camera never clips inside geometry.
                RigRun.CurrentArmLengthM = AllowedArmM;
            } else {
                const f32 RecoverAlpha = 1.0f - std::exp(-Rig.CollisionRecoverRatePerSec * SafeDeltaSec);
                RigRun.CurrentArmLengthM = glm::mix(RigRun.CurrentArmLengthM, AllowedArmM, RecoverAlpha);
            }

            if (auto* Projection = TargetWorld.TryGet<world::ProjectionComponent>(CameraEntity)) {
                Projection->FovYDeg = Rig.FovDeg;
            }

            CameraTransform.Position = PivotWorld.Translated(-LookDirection * RigRun.CurrentArmLengthM);
            CameraTransform.SetLookAt(PivotWorld);
        }
    );

    ActiveCount += StepFirstPersonCameras(TargetWorld, Inputs, Aims, MouseLockCount);
    LastActiveRigCount = ActiveCount;
    LastMouseLockRigCount = MouseLockCount;
    return ActiveCount > 0u;
}

std::optional<core::Quat> CameraRigEngine::ResolveFirstPersonLook(
    CameraRigDrawWorld SourceWorld,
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
        TurnLook(YawDeg, PitchDeg, PendingLookDelta, *Rig);
    }
    world::TransformComponent Turned = *CameraTransform;
    AimFirstPersonCamera(Turned, YawDeg, PitchDeg);
    return Turned.Rotation;
}

std::optional<CameraRigView> CameraRigEngine::ResolveThirdPersonView(
    CameraRigDrawWorld SourceWorld,
    const physics::PhysicsWorld& Physics,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta,
    const core::DVec3& PivotDrawOffset
) const {
    const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(CameraEntity);
    const auto* RigRun = SourceWorld.TryGet<ThirdPersonCameraRuntimeComponent>(CameraEntity);
    const auto* CameraTransform = SourceWorld.TryGet<world::TransformComponent>(CameraEntity);
    // The rig places a camera in world space, so a camera under a parent (ChildOf) is left as the tick drew it.
    if (Rig == nullptr || !Rig->Enabled || RigRun == nullptr || !RigRun->HasStarted || CameraTransform == nullptr ||
        SourceWorld.TryGet<world::ChildOfComponent>(CameraEntity) != nullptr) {
        return std::nullopt;
    }
    const world::EntityId TargetEntity = SourceWorld.Resolve(Rig->Target);
    if (!TargetEntity.IsValid()) {
        return std::nullopt;
    }
    const world::EntityId PivotEntity = ResolveOrbitPivot(SourceWorld, *Rig, TargetEntity);

    // The pivot the tick's camera looks at, carried along with the pivot as drawn this frame.
    const f32 TickYawRad = core::ToRadians(RigRun->OrbitYawDeg).Value;
    const core::Vec3 TickDirection = core::YawPitchForward(TickYawRad, core::ToRadians(RigRun->OrbitPitchDeg).Value);
    core::Degrees YawDeg = RigRun->OrbitYawDeg;
    core::Degrees PitchDeg = RigRun->OrbitPitchDeg;
    if (IsLocalPlayerTarget(SourceWorld, TargetEntity)) {
        TurnLook(YawDeg, PitchDeg, PendingLookDelta, *Rig);
    }
    const f32 YawRad = core::ToRadians(YawDeg).Value;
    const core::Vec3 LookDirection = core::YawPitchForward(YawRad, core::ToRadians(PitchDeg).Value);
    const core::Vec3 ShoulderShift = (core::YawRight(YawRad) - core::YawRight(TickYawRad)) * Rig->ShoulderOffsetM.x;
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
        *Rig,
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
    CameraRigDrawWorld SourceWorld,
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
    };
}

}  // namespace plana::gameplay
