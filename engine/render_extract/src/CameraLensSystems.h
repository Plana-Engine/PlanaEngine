#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::render_extract {

[[nodiscard]] core::Result<void> AddCameraLensSystems(world::SystemScheduler& Systems);

template <typename SourceType>
[[nodiscard]] std::optional<f32> ComputeCameraFocusTargetDistance(
    const SourceType& Source,
    const world::GlobalTransformComponent& CameraTransform,
    const world::DepthOfFieldComponent& Lens,
    f32 FaceCenterHeightM
) {
    const world::EntityId Target = Source.Resolve(Lens.FocusTarget);
    if (!Target.IsValid()) {
        return std::nullopt;
    }
    const auto* TargetTransform = Source.template TryGet<world::GlobalTransformComponent>(Target);
    if (TargetTransform == nullptr) {
        return std::nullopt;
    }

    core::WorldPosition64 FocusPoint = TargetTransform->Position;
    if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(Source, Target); Avatar != nullptr) {
        const auto ModelMatrices = anim::FindModelSpaceMatrices(Source, Target);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMatrices.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(TargetTransform->Rotation) * glm::scale(core::Mat4{1.0f}, TargetTransform->Scale);
            const core::Vec3 HeadOffset = core::Vec3{EntityMatrix * ModelMatrices[static_cast<usize>(HeadJoint)][3]};
            const core::Vec3 Up = glm::mat3_cast(TargetTransform->Rotation) * core::Axis::Up;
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
        return std::nullopt;
    }
    return std::max(0.05f, Distance);
}

}  // namespace plana::render_extract
