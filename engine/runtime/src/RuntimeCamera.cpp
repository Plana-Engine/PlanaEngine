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

    core::WorldPos64 FocusPoint = TargetTransform->Position;
    // Humanoids focus on the face center (head joint lifted by the Toon face-center height).
    if (const asset::HumanoidAvatarData* Avatar = Self->Anim.FindEntityAvatar(Target); Avatar != nullptr) {
        const auto ModelMats = Self->Anim.FindModelSpaceMatrices(Target);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMats.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(TargetTransform->Rotation) * glm::scale(core::Mat4{1.0f}, TargetTransform->Scale);
            const core::Vec3 HeadOffset = core::Vec3{EntityMatrix * ModelMats[static_cast<usize>(HeadJoint)][3]};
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

void Runtime::UpdateCameraFocus(f32 DeltaSeconds) {
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const world::TransformComponent& Transform, world::CameraComponent& Cam) {
            f32 Desired = std::max(0.05f, Cam.FocusDistanceM);
            if (Cam.FocusMode == world::CameraFocusMode::TrackTarget) {
                (void)ComputeCameraFocusTargetDistance(Transform, Cam, Desired);
            }
            const bool Snap = Cam.FocusMode == world::CameraFocusMode::Manual || Cam.CurrentFocusDistanceM <= 0.0f ||
                Cam.FocusSmoothingSpeed <= 0.0f || !std::isfinite(Cam.CurrentFocusDistanceM);
            if (Snap) {
                Cam.CurrentFocusDistanceM = Desired;
            } else {
                const f32 Blend = 1.0f - std::exp(-Cam.FocusSmoothingSpeed * std::clamp(DeltaSeconds, 0.0f, 0.25f));
                Cam.CurrentFocusDistanceM += (Desired - Cam.CurrentFocusDistanceM) * Blend;
            }
        }
    );
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSeconds) {
    if (Self->Config.DemoScene != render::DemoSceneKind::WorldScene) {
        return;
    }

    // Unreal-style viewport fly: vertical movement only while RMB is held. Keys come from the data-driven
    // "FreeCam" input context (content/config/input_bindings.json: fly_up / fly_down, Hot Reload).
    const bool RightMouseHeld = Input.IsDown(platform::InputButton::SecondaryAction);
    const bool AscendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCam", "fly_up", Input);
    const bool DescendHeld = RightMouseHeld && Self->InputActions.IsContextActionDown("FreeCam", "fly_down", Input);
    const bool HasMove = glm::dot(Input.MoveAxis, Input.MoveAxis) > 1e-6f || AscendHeld || DescendHeld;
    const bool HasLook = RightMouseHeld && glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    const world::EngineTuningParams& Params = Self->Tuning.GetEngineParams();
    f32 Speed = Params.CameraMoveSpeed;
    if (Input.IsDown(platform::InputButton::Sprint)) {
        Speed *= Params.CameraSprintMultiplier;
    }

    Self->ActiveWorld.EachDeterministic<world::NameComponent, world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/,
            const world::NameComponent& NameComp,
            world::TransformComponent& Transform,
            const world::CameraComponent& Cam) {
            if (!Cam.Primary || NameComp.Tag != "FreeCamera") {
                return;
            }

            if (HasLook) {
                const f32 YawDelta = Input.LookDelta.x * Params.CameraLookSensitivity;
                const f32 PitchDelta = -Input.LookDelta.y * Params.CameraLookSensitivity;

                const core::Vec3 CurForward = Transform.GetForward();
                const core::Vec3 CurRight = Transform.GetRight();
                const f32 CurPitch = std::asin(std::clamp(CurForward.y, -1.0f, 1.0f));
                const f32 HorizLenSq = CurForward.x * CurForward.x + CurForward.z * CurForward.z;
                // Yaw follows the engine +Z-forward convention (same as characters): 0 faces +Z, +90 deg faces
                // +X (the entity's left), so turning right (mouse right) decreases yaw.
                const f32 CurYaw =
                    (HorizLenSq > 1e-6f) ? std::atan2(CurForward.x, CurForward.z) : std::atan2(CurRight.z, -CurRight.x);

                constexpr f32 MaxPitch = glm::radians(89.0f);
                const f32 NewPitch = std::clamp(CurPitch + PitchDelta, -MaxPitch, MaxPitch);
                const f32 NewYaw = CurYaw - YawDelta;

                // Rotating +Z about +X by -pitch lifts it to +Y for positive pitch.
                const core::Quat YawQuat = glm::angleAxis(NewYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                const core::Quat PitchQuat = glm::angleAxis(-NewPitch, core::Vec3{1.0f, 0.0f, 0.0f});
                Transform.Rotation = glm::normalize(YawQuat * PitchQuat);
                if (Transform.ParentUuid.IsValid()) {
                    Transform.LocalRotation = Transform.Rotation;
                }
            }

            if (HasMove) {
                core::Vec3 LocalDirection =
                    Transform.GetRight() * Input.MoveAxis.x + Transform.GetForward() * Input.MoveAxis.y;
                if (AscendHeld) {
                    LocalDirection += core::Vec3{0.0f, 1.0f, 0.0f};
                }
                if (DescendHeld) {
                    LocalDirection -= core::Vec3{0.0f, 1.0f, 0.0f};
                }
                if (glm::dot(LocalDirection, LocalDirection) > 1e-6f) {
                    LocalDirection = glm::normalize(LocalDirection);
                    const core::Vec3 StepDelta = LocalDirection * (Speed * static_cast<f32>(DeltaSeconds));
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
