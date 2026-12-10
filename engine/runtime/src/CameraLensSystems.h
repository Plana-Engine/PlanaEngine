#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"

namespace plana::world {
class SystemScheduler;
}  // namespace plana::world

namespace plana::runtime {

// The camera lens systems (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   runtime.camera_lens (Input): gives every DepthOfField camera its focus pull state, in the fixed tick because a
//   per-frame stage may not add components (runtime.camera_focus updates it every rendered frame).
//   runtime.camera_focus (RenderSync): advances every DepthOfFieldRuntimeComponent's smoothed focus distance once per
//   rendered frame (a camera cut snaps it).
[[nodiscard]] bool AddCameraLensSystems(world::SystemScheduler& Systems, std::string& OutError);

// The view-axis distance from the camera to its DepthOfField.FocusTarget entity; a humanoid's focus point is its face
// center (head joint lifted by FaceCenterHeightM, ToonTuningParams). Source is a World or a system view reading
// GlobalTransform, SkinnedMeshRuntime and LeaderPose.
template <typename SourceType>
[[nodiscard]] bool ComputeCameraFocusTargetDistance(
    const SourceType& Source,
    const world::GlobalTransformComponent& CameraTransform,
    const world::DepthOfFieldComponent& Lens,
    f32 FaceCenterHeightM,
    f32& OutDistanceM
) {
    const world::EntityId Target = Source.Resolve(Lens.FocusTarget);
    if (!Target.IsValid()) {
        return false;
    }
    const auto* TargetTransform = Source.template TryGet<world::GlobalTransformComponent>(Target);
    if (TargetTransform == nullptr) {
        return false;
    }

    core::WorldPosition64 FocusPoint = TargetTransform->Position;
    if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(Source, Target); Avatar != nullptr) {
        const auto ModelMatrices = anim::FindModelSpaceMatrices(Source, Target);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMatrices.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(TargetTransform->Rotation) * glm::scale(core::Mat4{1.0f}, TargetTransform->Scale);
            const core::Vec3 HeadOffset = core::Vec3{EntityMatrix * ModelMatrices[static_cast<usize>(HeadJoint)][3]};
            const core::Vec3 Up = glm::mat3_cast(TargetTransform->Rotation) * core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 FaceLift = FaceCenterHeightM * std::abs(TargetTransform->Scale.y);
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

}  // namespace plana::runtime
