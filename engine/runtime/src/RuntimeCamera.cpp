// Camera focus pulls (DoF TrackTarget) and the free fly camera.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>
#include <utility>
#include <vector>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

bool Runtime::ComputeCameraFocusTargetDistance(
    const world::GlobalTransformComponent& CameraTransform,
    const world::DepthOfFieldComponent& Lens,
    f32& OutDistanceM
) const {
    const world::EntityId Target = Self->ActiveWorld.Resolve(Lens.FocusTarget);
    if (!Target.IsValid()) {
        return false;
    }
    const auto* TargetTransform = Self->ActiveWorld.TryGet<world::GlobalTransformComponent>(Target);
    if (TargetTransform == nullptr) {
        return false;
    }

    core::WorldPosition64 FocusPoint = TargetTransform->Position;
    // Humanoids focus on the face center (head joint lifted by the Toon face-center height).
    if (const asset::HumanoidAvatarData* Avatar = Self->Animation.FindEntityAvatar(Target); Avatar != nullptr) {
        const auto ModelMatrices = Self->Animation.FindModelSpaceMatrices(Target);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMatrices.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(TargetTransform->Rotation) * glm::scale(core::Mat4{1.0f}, TargetTransform->Scale);
            const core::Vec3 HeadOffset = core::Vec3{EntityMatrix * ModelMatrices[static_cast<usize>(HeadJoint)][3]};
            const core::Vec3 Up = glm::mat3_cast(TargetTransform->Rotation) * core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 FaceLift =
                Self->ToonTuning.GetProfile({}).Shading.FaceCenterHeightM * std::abs(TargetTransform->Scale.y);
            const core::Vec3 Offset = HeadOffset + Up * FaceLift;
            FocusPoint.X += static_cast<f64>(Offset.x);
            FocusPoint.Y += static_cast<f64>(Offset.y);
            FocusPoint.Z += static_cast<f64>(Offset.z);
        }
    }

    const core::Vec3 ToTarget = FocusPoint.ToCameraRelative(CameraTransform.Position);
    const f32 Distance = glm::dot(ToTarget, glm::normalize(CameraTransform.GetForward()));
    if (!std::isfinite(Distance)) {
        return false;
    }
    // Targets beside or behind the camera clamp to the closest focusable distance.
    OutDistanceM = std::max(0.05f, Distance);
    return true;
}

world::EntityId Runtime::UpdateActiveCamera() {
    world::World& World = Self->ActiveWorld;
    const world::ActiveCameraChoice Choice = world::SelectActiveCamera(World);
    const world::EntityId Previous = world::ActiveCameraOf(World);
    if (Choice.Ambiguous && Choice.Entity != Previous) {
        const auto* Name = World.TryGet<world::NameComponent>(Choice.Entity);
        PLANA_LOG_WARN(
            Runtime,
            "Several active cameras share the highest Order; using '{}' (the lowest entity id). Give the others "
            "IsActive false or a lower Order",
            Name != nullptr ? Name->Name : std::string("<unnamed>")
        );
    }
    World.SetResource(world::ActiveCamera{.Entity = Choice.Entity});
    return Choice.Entity;
}

void Runtime::UpdateCameraFocus(f32 DeltaSec) {
    // runtime.camera_lens adds and removes the DepthOfFieldRuntime components in the fixed tick (a per-frame stage
    // may not); an entity given DepthOfField since then gets its focus from the next frame after a tick.
    world::World& World = Self->ActiveWorld;
    const world::World& ReadWorld = World;
    std::vector<world::EntityId> Lenses;
    ReadWorld.EachDeterministic<world::DepthOfFieldComponent>([&](world::EntityId Entity,
                                                                  const world::DepthOfFieldComponent& /*Lens*/) {
        Lenses.push_back(Entity);
    });
    for (const world::EntityId Entity : Lenses) {
        const auto* Lens = ReadWorld.TryGet<world::DepthOfFieldComponent>(Entity);
        const auto* Transform = ReadWorld.TryGet<world::GlobalTransformComponent>(Entity);
        auto* Focus = World.TryGet<world::DepthOfFieldRuntimeComponent>(RuntimeWrite, Entity);
        if (Lens == nullptr || Transform == nullptr || Focus == nullptr) {
            continue;
        }
        const auto* Camera = ReadWorld.TryGet<world::CameraComponent>(Entity);
        const u32 CutSerial = Camera != nullptr ? Camera->CutSerial : 0u;
        f32 Desired = Lens->FocusDistanceM;
        if (Lens->FocusMode == world::CameraFocusMode::TrackTarget) {
            (void)ComputeCameraFocusTargetDistance(*Transform, *Lens, Desired);
        }
        const bool Snap = Lens->FocusMode == world::CameraFocusMode::Manual || Focus->FocusDistanceM <= 0.0f ||
            Lens->FocusSmoothingPerSec <= 0.0f || !std::isfinite(Focus->FocusDistanceM) ||
            Focus->CutSerial != CutSerial;
        if (Snap) {
            Focus->FocusDistanceM = Desired;
        } else {
            const f32 Blend = 1.0f - std::exp(-Lens->FocusSmoothingPerSec * std::clamp(DeltaSec, 0.0f, 0.25f));
            Focus->FocusDistanceM += (Desired - Focus->FocusDistanceM) * Blend;
        }
        Focus->CutSerial = CutSerial;
    }
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec) {
    // Unreal-style viewport fly: vertical movement and turning only while "look" (RMB) is held. Keys come from the
    // data-driven "FreeCamera" input context (content/config/input_actions.json, Hot Reload).
    const bool RightMouseHeld = Self->InputActions.IsContextActionDown("FreeCamera", "look", Input);
    const core::Vec2 MoveVector = Self->InputActions.EvaluateContextMoveVector("FreeCamera", Input);
    const bool AscendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCamera", "fly_up", Input);
    const bool DescendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCamera", "fly_down", Input);
    const bool HasMove = glm::dot(MoveVector, MoveVector) > 1e-6f || AscendHeld || DescendHeld;
    const bool HasLook = RightMouseHeld && glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    const world::EngineTuningParams& Params = Self->EngineTuning.GetEngineParams();
    f32 Speed = Params.CameraMoveSpeed;
    if (Self->InputActions.IsContextActionDown("FreeCamera", "sprint", Input)) {
        Speed *= Params.CameraSprintMultiplier;
    }

    world::World& World = Self->ActiveWorld;
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* FreeFly = std::as_const(World).TryGet<world::FreeFlyCameraComponent>(CameraEntity);
    if (FreeFly == nullptr || !FreeFly->Enabled) {
        return;
    }
    auto* TransformPtr = World.TryGet<world::TransformComponent>(CameraEntity);
    if (TransformPtr == nullptr) {
        return;
    }
    world::TransformComponent& Transform = *TransformPtr;

    if (HasLook) {
        const f32 YawDelta = Input.LookDelta.x * Params.CameraLookSensitivity;
        const f32 PitchDelta = -Input.LookDelta.y * Params.CameraLookSensitivity;

        const core::Vec3 CurrentForward = Transform.GetForward();
        const core::Vec3 CurrentRight = Transform.GetRight();
        const f32 CurrentPitch = std::asin(std::clamp(CurrentForward.y, -1.0f, 1.0f));
        const f32 HorizontalLengthSquared = CurrentForward.x * CurrentForward.x + CurrentForward.z * CurrentForward.z;
        // Yaw follows the engine +Z-forward convention (same as characters): 0 faces +Z, +90 deg faces
        // +X (the entity's left), so turning right (mouse right) decreases yaw.
        const f32 CurrentYaw = (HorizontalLengthSquared > 1e-6f) ? core::YawOf(CurrentForward)
                                                                 : std::atan2(CurrentRight.z, -CurrentRight.x);

        constexpr f32 MaxPitch = glm::radians(89.0f);
        const f32 NewPitch = std::clamp(CurrentPitch + PitchDelta, -MaxPitch, MaxPitch);
        const f32 NewYaw = CurrentYaw - YawDelta;

        // Rotating +Z about +X by -pitch lifts it to +Y for positive pitch.
        const core::Quat YawQuat = glm::angleAxis(NewYaw, core::Vec3{0.0f, 1.0f, 0.0f});
        const core::Quat PitchQuat = glm::angleAxis(-NewPitch, core::Vec3{1.0f, 0.0f, 0.0f});
        Transform.Rotation = glm::normalize(YawQuat * PitchQuat);
    }

    if (HasMove) {
        core::Vec3 LocalDirection = Transform.GetRight() * MoveVector.x + Transform.GetForward() * MoveVector.y;
        if (AscendHeld) {
            LocalDirection += core::Vec3{0.0f, 1.0f, 0.0f};
        }
        if (DescendHeld) {
            LocalDirection -= core::Vec3{0.0f, 1.0f, 0.0f};
        }
        if (glm::dot(LocalDirection, LocalDirection) > 1e-6f) {
            LocalDirection = glm::normalize(LocalDirection);
            const core::Vec3 StepDelta = LocalDirection * (Speed * static_cast<f32>(DeltaSec));
            Transform.Position = Transform.Position.Translated(StepDelta);
        }
    }
}

}  // namespace plana::runtime
