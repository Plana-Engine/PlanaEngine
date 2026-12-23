#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <thread>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Assert.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f32 MinFocusRadiusM = 0.1f;

}  // namespace

world::EntityId Runtime::UpdateActiveCamera() {
    return world::UpdateActiveCamera(Self->ActiveWorld);
}

void Runtime::PlaceViewerCamera(const core::WorldPosition64& Position, const core::Quat& Rotation) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    Viewer.Pose.Position = Position;
    Viewer.Pose.Rotation = Rotation;
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept {
    const world::World& World = Self->ActiveWorld;
    const auto* const Projection = World.TryGet<world::ProjectionComponent>(world::ActiveCameraOf(World));
    const core::Degrees FovY = Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
    const f32 HalfFovY = 0.5f * core::ToRadians(FovY).Value;
    const f32 DistanceM = std::max(RadiusM, MinFocusRadiusM) / std::sin(HalfFovY);
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    Viewer.Pose.Position = Center.Translated(-Viewer.Pose.GetForward() * DistanceM);
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec) {
    const auto& Bindings = Self->ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const bool RightMouseHeld =
        platform::InputActionMap::IsContextActionDown(Bindings, platform::FreeCameraInputContext, "fly_look"_id, Input);
    // Without the right button the Editor's own keys use W, E and R.
    const core::Vec2 MoveVector = Self->ViewerCamera.Enabled && !RightMouseHeld
        ? core::Vec2{0.0f, 0.0f}
        : platform::InputActionMap::EvaluateContextMoveVector(Bindings, platform::FreeCameraInputContext, Input);
    const bool AscendHeld = RightMouseHeld &&
        platform::InputActionMap::IsContextActionDown(Bindings, platform::FreeCameraInputContext, "fly_up"_id, Input);
    const bool DescendHeld = RightMouseHeld &&
        platform::InputActionMap::IsContextActionDown(Bindings, platform::FreeCameraInputContext, "fly_down"_id, Input);
    const bool HasMove = glm::dot(MoveVector, MoveVector) > 1e-6f || AscendHeld || DescendHeld;
    const bool HasLook = RightMouseHeld && glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    auto& Viewer = Self->ViewerCamera;
    if (Viewer.Enabled && !Viewer.Placed) {
        return;
    }
    const world::World& World = Self->ActiveWorld;
    const auto Camera = Viewer.Enabled ? world::EntityId{} : world::ActiveCameraOf(World);
    const auto* Current = Viewer.Enabled ? &Viewer.Pose : World.TryGet<world::TransformComponent>(Camera);
    const auto* InputControls = Viewer.Enabled ? &Viewer.Controls : World.TryGet<world::FreeFlyCameraComponent>(Camera);
    if (Current == nullptr || InputControls == nullptr) {
        return;
    }
    auto Transform = *Current;
    const auto& Controls = *InputControls;
    f32 Speed = Controls.MoveSpeedMps;
    if (platform::InputActionMap::IsContextActionDown(
            Bindings,
            platform::FreeCameraInputContext,
            "fly_fast"_id,
            Input
        )) {
        Speed *= Controls.SprintMultiplier;
    }

    if (HasLook) {
        const f32 YawDelta = Input.LookDelta.x * Controls.LookTurnPerPixelRad;
        const f32 PitchDelta = -Input.LookDelta.y * Controls.LookTurnPerPixelRad;

        const core::Vec3 CurrentForward = Transform.GetForward();
        const core::Vec3 CurrentRight = Transform.GetRight();
        const f32 CurrentPitch = std::asin(std::clamp(CurrentForward.y, -1.0f, 1.0f));
        const f32 HorizontalLengthSquared = CurrentForward.x * CurrentForward.x + CurrentForward.z * CurrentForward.z;
        const f32 CurrentYaw = (HorizontalLengthSquared > 1e-6f) ? core::YawOf(CurrentForward)
                                                                 : std::atan2(-CurrentRight.z, CurrentRight.x);

        constexpr f32 MaxPitch = glm::radians(89.0f);
        const f32 NewPitch = std::clamp(CurrentPitch + PitchDelta, -MaxPitch, MaxPitch);
        const f32 NewYaw = CurrentYaw - YawDelta;

        const core::Quat YawQuat = glm::angleAxis(NewYaw, core::Axis::Up);
        const core::Quat PitchQuat = glm::angleAxis(NewPitch, core::Axis::Right);
        Transform.Rotation = glm::normalize(YawQuat * PitchQuat);
    }

    if (HasMove) {
        core::Vec3 LocalDirection = Transform.GetRight() * MoveVector.x + Transform.GetForward() * MoveVector.y;
        if (AscendHeld) {
            LocalDirection += core::Axis::Up;
        }
        if (DescendHeld) {
            LocalDirection -= core::Axis::Up;
        }
        if (glm::dot(LocalDirection, LocalDirection) > 1e-6f) {
            LocalDirection = glm::normalize(LocalDirection);
            const core::Vec3 StepDelta = LocalDirection * (Speed * static_cast<f32>(DeltaSec));
            Transform.Position = Transform.Position.Translated(StepDelta);
        }
    }
    if (Viewer.Enabled) {
        Viewer.Pose = Transform;
    } else {
        Self->ActiveWorld.Set(Camera, Transform);
    }
}

}  // namespace plana::runtime
