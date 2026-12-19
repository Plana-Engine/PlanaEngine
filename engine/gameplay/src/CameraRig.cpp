#include "plana/gameplay/CameraRig.h"

#include <algorithm>
#include <array>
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
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using ResolvedAims = std::vector<std::pair<world::EntityId, CameraAimRequest>>;

[[nodiscard]] const CameraAimRequest* FindAim(const ResolvedAims& Aims, world::EntityId Camera) noexcept {
    const CameraAimRequest* Found = nullptr;
    for (const auto& [Entity, Aim] : Aims) {
        if (Entity == Camera) {
            Found = &Aim;
        }
    }
    return Found;
}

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
    const std::array Ignore{TargetEntity, SecondaryIgnoreEntity};
    physics::SphereSweepQuery Probe{};
    Probe.Start = PivotWorld;
    Probe.End = PivotWorld.Translated(-LookDirection * DesiredArmM);
    Probe.Radius = Rig.ProbeSphereRadiusM;
    Probe.Filter.LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer);
    Probe.Filter.MotionMask = physics::StaticAndKinematicMotionMask;
    Probe.Filter.IgnoreEntities = Ignore;
    const physics::SweepHit Hit = Physics.SweepSphereClosest(Probe);
    if (!Hit.Hit) {
        return DesiredArmM;
    }
    OutOccluded = true;
    return std::max(Rig.MinWallClearanceDistanceM, static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f);
}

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

template <typename SourceType>
[[nodiscard]] bool IsLocalPlayerTarget(const SourceType& SourceWorld, world::EntityId Target) {
    const auto* const Player = SourceWorld.template TryGet<PlayerComponent>(FindControllingPlayer(SourceWorld, Target));
    return Player != nullptr && Player->Slot == 0u;
}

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

void AimFirstPersonCamera(world::TransformComponent& CameraTransform, core::Degrees YawDeg, core::Degrees PitchDeg) {
    const core::Vec3 LookDirection =
        core::YawPitchForward(core::ToRadians(YawDeg).Value, core::ToRadians(PitchDeg).Value);
    CameraTransform.SetLookAt(CameraTransform.Position.Translated(LookDirection));
}

void StepFirstPersonCameras(CameraRigStepWorld& TargetWorld, const PlayerInputs& Inputs, const ResolvedAims& Aims) {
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
            const world::EntityId TargetEntity = FindFollowedEntity(ReadWorld, Rig);
            if (!TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTransform = ReadWorld.TryGet<world::TransformComponent>(TargetEntity);
            if (TargetTransform == nullptr) {
                return;
            }
            if (Look->Followed.Id != ReadWorld.GetUuid(TargetEntity)) {
                if (Look->Followed.IsSet()) {
                    Look->YawDeg = Rig.StartYawDeg;
                    Look->PitchDeg = Rig.StartPitchDeg;
                    CameraTransform.MarkTeleported();
                }
                Look->Followed = ReadWorld.MakeRef(TargetEntity);
            }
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
}

}  // namespace

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "ThirdPersonCamera",
            "3rd-person spring-arm orbit camera controller with wall avoidance."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field("FollowPlayerSlot", &ThirdPersonCameraComponent::FollowPlayerSlot)
            .Describe("Player slot whose controlled character the camera follows while Target is unset")
            .Field("Target", &ThirdPersonCameraComponent::Target)
            .Describe("Uuid of an entity to follow instead of the player's character (cutscene, spectating)")
            .Field("PivotOverride", &ThirdPersonCameraComponent::PivotOverride)
            .ReadOnly()
            .Describe(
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
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraRuntimeComponent>(
            "ThirdPersonCameraRuntime",
            "Look direction and spring-arm length the camera rig computed (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("OrbitYawDeg", &ThirdPersonCameraRuntimeComponent::OrbitYawDeg)
            .Field("OrbitPitchDeg", &ThirdPersonCameraRuntimeComponent::OrbitPitchDeg)
            .Field("CurrentArmLengthM", &ThirdPersonCameraRuntimeComponent::CurrentArmLengthM)
            .Field("WallOccluded", &ThirdPersonCameraRuntimeComponent::WallOccluded)
            .Field("Followed", &ThirdPersonCameraRuntimeComponent::Followed)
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
            .Field("FollowPlayerSlot", &FirstPersonCameraComponent::FollowPlayerSlot)
            .Describe("Player slot whose controlled character the camera rides on while Target is unset")
            .Field("Target", &FirstPersonCameraComponent::Target)
            .Describe("Uuid of a character to ride on instead of the player's character (cutscene, spectating)")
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
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<FirstPersonCameraRuntimeComponent>(
                                                       "FirstPersonCameraRuntime",
                                                       "Look direction the first-person rig computed (runtime only)"
    )
                                                       .MarkRuntimeOnly()
                                                       .Field("YawDeg", &FirstPersonCameraRuntimeComponent::YawDeg)
                                                       .Field("PitchDeg", &FirstPersonCameraRuntimeComponent::PitchDeg)
                                                       .Field("Followed", &FirstPersonCameraRuntimeComponent::Followed)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraAimRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraAimRequest>("CameraAimRequest", "Turns a camera rig to look along a yaw and pitch")
            .Field("Camera", &CameraAimRequest::Camera)
            .Describe("Uuid of the camera rig entity")
            .Field("YawDeg", &CameraAimRequest::YawDeg)
            .Field("PitchDeg", &CameraAimRequest::PitchDeg)
            .Build();
    return Descriptor;
}

void RegisterCameraRigComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ThirdPersonCameraComponent>();
    TargetWorld.RegisterComponent<ThirdPersonCameraRuntimeComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraRuntimeComponent>();
    TargetWorld.RegisterRequest<CameraAimRequest>();
}

void StepCameraRigs(CameraRigStepWorld TargetWorld) {
    PLANA_PROFILE_SCOPE("StepCameraRigs");
    const physics::PhysicsWorld& Physics = TargetWorld.GetResource<physics::PhysicsWorld>();
    const PlayerInputs& Inputs = TargetWorld.GetResource<PlayerInputs>();
    const f32 SafeDeltaSec = std::max(0.0f, TargetWorld.GetResource<world::FixedTime>().DeltaSec);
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
            const world::EntityId TargetEntity = FindFollowedEntity(TargetWorld, Rig);
            if (!TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTransform = TargetWorld.TryGet<world::TransformComponent>(TargetEntity);
            if (TargetTransform == nullptr) {
                return;
            }
            if (RigRun.Followed.Id != TargetWorld.GetUuid(TargetEntity)) {
                if (RigRun.Followed.IsSet()) {
                    RigRun.HasStarted = false;
                    CameraTransform.MarkTeleported();
                }
                RigRun.Followed = TargetWorld.MakeRef(TargetEntity);
            }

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

    StepFirstPersonCameras(TargetWorld, Inputs, Aims);
}

std::optional<core::Quat> ResolveFirstPersonLook(
    CameraRigDrawWorld SourceWorld,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta
) {
    const auto* Rig = SourceWorld.TryGet<FirstPersonCameraComponent>(CameraEntity);
    const auto* Look = SourceWorld.TryGet<FirstPersonCameraRuntimeComponent>(CameraEntity);
    const auto* CameraTransform = SourceWorld.TryGet<world::TransformComponent>(CameraEntity);
    if (Rig == nullptr || !Rig->Enabled || Look == nullptr || !Look->HasStarted || CameraTransform == nullptr) {
        return std::nullopt;
    }
    core::Degrees YawDeg = Look->YawDeg;
    core::Degrees PitchDeg = Look->PitchDeg;
    if (IsLocalPlayerTarget(SourceWorld, FindFollowedEntity(SourceWorld, *Rig))) {
        TurnLook(YawDeg, PitchDeg, PendingLookDelta, *Rig);
    }
    world::TransformComponent Turned = *CameraTransform;
    AimFirstPersonCamera(Turned, YawDeg, PitchDeg);
    return Turned.Rotation;
}

std::optional<CameraRigView> ResolveThirdPersonView(
    CameraRigDrawWorld SourceWorld,
    const physics::PhysicsWorld& Physics,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta,
    const core::DVec3& PivotDrawOffset
) {
    const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(CameraEntity);
    const auto* RigRun = SourceWorld.TryGet<ThirdPersonCameraRuntimeComponent>(CameraEntity);
    const auto* CameraTransform = SourceWorld.TryGet<world::TransformComponent>(CameraEntity);
    if (Rig == nullptr || !Rig->Enabled || RigRun == nullptr || !RigRun->HasStarted || CameraTransform == nullptr ||
        SourceWorld.TryGet<world::ChildOfComponent>(CameraEntity) != nullptr) {
        return std::nullopt;
    }
    const world::EntityId TargetEntity = FindFollowedEntity(SourceWorld, *Rig);
    if (!TargetEntity.IsValid()) {
        return std::nullopt;
    }
    const world::EntityId PivotEntity = ResolveOrbitPivot(SourceWorld, *Rig, TargetEntity);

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

world::EntityId FindThirdPersonPivot(CameraRigDrawWorld SourceWorld, world::EntityId CameraEntity) {
    const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(CameraEntity);
    if (Rig == nullptr) {
        return world::EntityId{};
    }
    const world::EntityId TargetEntity = FindFollowedEntity(SourceWorld, *Rig);
    return TargetEntity.IsValid() ? ResolveOrbitPivot(SourceWorld, *Rig, TargetEntity) : world::EntityId{};
}

bool WantsMouseLock(const world::World& SourceWorld) {
    const world::EntityId Camera = world::ActiveCameraOf(SourceWorld);
    if (const auto* Rig = SourceWorld.TryGet<FirstPersonCameraComponent>(Camera)) {
        return Rig->Enabled && Rig->LockMouse && FindFollowedEntity(SourceWorld, *Rig).IsValid();
    }
    if (const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(Camera)) {
        return Rig->Enabled && Rig->LockMouse && FindFollowedEntity(SourceWorld, *Rig).IsValid();
    }
    return false;
}

core::Json InspectCameraRigs(const world::World& SourceWorld) {
    u32 Following = 0;
    const auto Count = [&](world::EntityId /*Camera*/, const auto& Rig) {
        Following += Rig.Enabled && FindFollowedEntity(SourceWorld, Rig).IsValid() ? 1u : 0u;
    };
    SourceWorld.Each<FirstPersonCameraComponent>(Count);
    SourceWorld.Each<ThirdPersonCameraComponent>(Count);
    return core::Json{
        {"subsystem", "plana::gameplay camera rigs"},
        {"active_rigs", Following},
        {"wants_mouse_lock", WantsMouseLock(SourceWorld)},
    };
}

}  // namespace plana::gameplay
