// Camera focus pulls (DoF TrackTarget) and the free fly camera.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

bool Runtime::ComputeCameraFocusTargetDistance(
    const world::TransformComponent& CameraTransform,
    const world::CameraComponent& Camera,
    f32& OutDistanceM
) const {
    if (!Camera.FocusTargetUuid.IsValid()) {
        return false;
    }
    const world::EntityId Target = Self->ActiveWorld.FindEntityByUuid(Camera.FocusTargetUuid);
    if (!Self->ActiveWorld.IsAlive(Target)) {
        return false;
    }
    const auto* TargetTransform = Self->ActiveWorld.TryGet<world::TransformComponent>(Target);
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
                Self->ToonLook.GetProfile({}).Shading.FaceCenterHeightM * std::abs(TargetTransform->Scale.y);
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

void Runtime::UpdateCameraFocus(f32 DeltaSec) {
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const world::TransformComponent& Transform, world::CameraComponent& Camera) {
            f32 Desired = std::max(0.05f, Camera.FocusDistanceM);
            if (Camera.FocusMode == world::CameraFocusMode::TrackTarget) {
                (void)ComputeCameraFocusTargetDistance(Transform, Camera, Desired);
            }
            const bool Snap = Camera.FocusMode == world::CameraFocusMode::Manual ||
                Camera.CurrentFocusDistanceM <= 0.0f || Camera.FocusSmoothingSpeed <= 0.0f ||
                !std::isfinite(Camera.CurrentFocusDistanceM);
            if (Snap) {
                Camera.CurrentFocusDistanceM = Desired;
            } else {
                const f32 Blend = 1.0f - std::exp(-Camera.FocusSmoothingSpeed * std::clamp(DeltaSec, 0.0f, 0.25f));
                Camera.CurrentFocusDistanceM += (Desired - Camera.CurrentFocusDistanceM) * Blend;
            }
        }
    );
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec) {
    if (Self->Config.DemoScene != render::DemoSceneKind::WorldScene) {
        return;
    }

    // Unreal-style viewport fly: vertical movement and turning only while "look" (RMB) is held. Keys come from the
    // data-driven "FreeCamera" input context (content/config/input_bindings.json, Hot Reload).
    const bool RightMouseHeld = Self->InputActions.IsContextActionDown("FreeCamera", "look", Input);
    const core::Vec2 MoveVector = Self->InputActions.EvaluateContextMoveVector("FreeCamera", Input);
    const bool AscendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCamera", "fly_up", Input);
    const bool DescendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCamera", "fly_down", Input);
    const bool HasMove = glm::dot(MoveVector, MoveVector) > 1e-6f || AscendHeld || DescendHeld;
    const bool HasLook = RightMouseHeld && glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    const world::EngineTuningParams& Params = Self->Tuning.GetEngineParams();
    f32 Speed = Params.CameraMoveSpeed;
    if (Self->InputActions.IsContextActionDown("FreeCamera", "sprint", Input)) {
        Speed *= Params.CameraSprintMultiplier;
    }

    Self->ActiveWorld.EachDeterministic<world::NameComponent, world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/,
            const world::NameComponent& EntityName,
            world::TransformComponent& Transform,
            const world::CameraComponent& Camera) {
            if (!Camera.Primary || EntityName.Tag != "FreeCamera") {
                return;
            }

            if (HasLook) {
                const f32 YawDelta = Input.LookDelta.x * Params.CameraLookSensitivity;
                const f32 PitchDelta = -Input.LookDelta.y * Params.CameraLookSensitivity;

                const core::Vec3 CurrentForward = Transform.GetForward();
                const core::Vec3 CurrentRight = Transform.GetRight();
                const f32 CurrentPitch = std::asin(std::clamp(CurrentForward.y, -1.0f, 1.0f));
                const f32 HorizontalLengthSquared =
                    CurrentForward.x * CurrentForward.x + CurrentForward.z * CurrentForward.z;
                // Yaw follows the engine +Z-forward convention (same as characters): 0 faces +Z, +90 deg faces
                // +X (the entity's left), so turning right (mouse right) decreases yaw.
                const f32 CurrentYaw = (HorizontalLengthSquared > 1e-6f)
                    ? std::atan2(CurrentForward.x, CurrentForward.z)
                    : std::atan2(CurrentRight.z, -CurrentRight.x);

                constexpr f32 MaxPitch = glm::radians(89.0f);
                const f32 NewPitch = std::clamp(CurrentPitch + PitchDelta, -MaxPitch, MaxPitch);
                const f32 NewYaw = CurrentYaw - YawDelta;

                // Rotating +Z about +X by -pitch lifts it to +Y for positive pitch.
                const core::Quat YawQuat = glm::angleAxis(NewYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                const core::Quat PitchQuat = glm::angleAxis(-NewPitch, core::Vec3{1.0f, 0.0f, 0.0f});
                Transform.Rotation = glm::normalize(YawQuat * PitchQuat);
                if (Transform.ParentUuid.IsValid()) {
                    Transform.LocalRotation = Transform.Rotation;
                }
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
                    if (Transform.ParentUuid.IsValid()) {
                        Transform.LocalOffset += StepDelta;
                    }
                    Transform.Position = Transform.Position.Translated(StepDelta);
                }
            }
        }
    );
}

}  // namespace plana::runtime
