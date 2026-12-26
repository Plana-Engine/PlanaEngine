#include <algorithm>
#include <cmath>

#include "RuntimeImpl.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f32 MinFocusRadiusM = 0.1f;

// Unreal's viewport: a wheel step moves a fixed distance, and the fly speed also sets how far a pan goes.
constexpr f32 ZoomStepM = 1.0f;
constexpr f32 SpeedPerWheelStep = 1.2f;
constexpr f32 SpeedRange = 10.0f;
constexpr f32 PanSecPerPixel = 0.00125f;

struct FreeCameraInput {
    core::Vec2 Move{0.0f, 0.0f};
    f32 Climb = 0.0f;
    core::Vec2 LookPixels{0.0f, 0.0f};
    bool Fast = false;

    [[nodiscard]] bool IsIdle() const noexcept {
        return Move == core::Vec2{0.0f, 0.0f} && Climb == 0.0f && LookPixels == core::Vec2{0.0f, 0.0f};
    }
};

[[nodiscard]] FreeCameraInput ReadFreeCameraInput(
    const platform::InputBindingsParams& Bindings,
    const platform::InputFrame& Input,
    bool MovesOnlyWhileLooking
) {
    const auto IsDown = [&](core::StringId Action) {
        return platform::InputActionMap::IsContextActionDown(Bindings, platform::FreeCameraInputContext, Action, Input);
    };
    FreeCameraInput Out{.Fast = IsDown("fly_fast"_id)};
    const bool Looking = IsDown("fly_look"_id);
    if (Looking) {
        Out.LookPixels = Input.LookDelta;
        Out.Climb = (IsDown("fly_up"_id) ? 1.0f : 0.0f) - (IsDown("fly_down"_id) ? 1.0f : 0.0f);
    }
    if (Looking || !MovesOnlyWhileLooking) {
        Out.Move =
            platform::InputActionMap::EvaluateContextMoveVector(Bindings, platform::FreeCameraInputContext, Input);
    }
    return Out;
}

[[nodiscard]] core::Quat TurnFreeCamera(const world::TransformComponent& Pose, core::Vec2 TurnRad) {
    constexpr f32 MaxPitchRad = glm::radians(89.0f);
    const core::Vec3 Forward = Pose.GetForward();
    const core::Vec3 Right = Pose.GetRight();
    const bool LooksStraightUpOrDown = glm::length(core::Vec2{Forward.x, Forward.z}) <= 1e-3f;
    const f32 YawRad = LooksStraightUpOrDown ? std::atan2(-Right.z, Right.x) : core::YawOf(Forward);
    const f32 PitchRad = std::asin(std::clamp(Forward.y, -1.0f, 1.0f));
    return glm::normalize(
        glm::angleAxis(YawRad - TurnRad.x, core::Axis::Up) *
        glm::angleAxis(std::clamp(PitchRad - TurnRad.y, -MaxPitchRad, MaxPitchRad), core::Axis::Right)
    );
}

void MoveFreeCamera(
    world::TransformComponent& InOutPose,
    const world::FreeFlyCameraComponent& Controls,
    const FreeCameraInput& Input,
    f64 DeltaSec
) {
    if (Input.LookPixels != core::Vec2{0.0f, 0.0f}) {
        InOutPose.Rotation = TurnFreeCamera(InOutPose, Input.LookPixels * Controls.LookTurnPerPixelRad);
    }
    const core::Vec3 Direction =
        InOutPose.GetRight() * Input.Move.x + InOutPose.GetForward() * Input.Move.y + core::Axis::Up * Input.Climb;
    if (glm::dot(Direction, Direction) > 1e-6f) {
        const f32 SpeedMps = Controls.MoveSpeedMps * (Input.Fast ? Controls.SprintMultiplier : 1.0f);
        InOutPose.Position =
            InOutPose.Position.Translated(glm::normalize(Direction) * (SpeedMps * static_cast<f32>(DeltaSec)));
    }
}

}  // namespace

world::EntityId Runtime::UpdateActiveCamera() {
    return world::UpdateActiveCamera(Self->ActiveWorld);
}

core::Degrees Runtime::Impl::GameCameraFovY() const {
    const world::World& World = ActiveWorld;
    const auto* const Projection = World.TryGet<world::ProjectionComponent>(world::ActiveCameraOf(World));
    return Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
}

void Runtime::PlaceViewerCamera(const core::WorldPosition64& Position, const core::Quat& Rotation) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    Viewer.Pose.Position = Position;
    Viewer.Pose.Rotation = Rotation;
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept {
    const core::Degrees FovY = Self->ViewerCamera.FovY.value_or(Self->GameCameraFovY());
    const f32 HalfFovY = 0.5f * core::ToRadians(FovY).Value;
    const render::Renderer* const View = Self->RendererLayer.get();
    const f32 Aspect = View != nullptr && View->GetViewportHeight() > 0u
        ? static_cast<f32>(View->GetViewportWidth()) / static_cast<f32>(View->GetViewportHeight())
        : 1.0f;
    const f32 HalfNarrow = std::min(HalfFovY, std::atan(std::tan(HalfFovY) * Aspect));
    const f32 DistanceM = std::max(RadiusM, MinFocusRadiusM) / std::sin(HalfNarrow);
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    Viewer.ReachM = 2.0f * (DistanceM + RadiusM);
    Viewer.Pose.Position = Center.Translated(-Viewer.Pose.GetForward() * DistanceM);
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::ZoomViewerCamera(f32 WheelSteps) noexcept {
    world::TransformComponent& Pose = Self->ViewerCamera.Pose;
    Pose.Position = Pose.Position.Translated(Pose.GetForward() * (WheelSteps * ZoomStepM));
}

void Runtime::ScaleViewerCameraSpeed(f32 WheelSteps) noexcept {
    constexpr f32 DefaultSpeedMps = world::FreeFlyCameraComponent{}.MoveSpeedMps;
    f32& SpeedMps = Self->ViewerCamera.Controls.MoveSpeedMps;
    SpeedMps = std::clamp(
        SpeedMps * std::pow(SpeedPerWheelStep, WheelSteps),
        DefaultSpeedMps / SpeedRange,
        DefaultSpeedMps * SpeedRange
    );
}

void Runtime::PanViewerCamera(core::Vec2 MousePixels) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    const core::Vec3 Direction = Viewer.Pose.GetRight() * MousePixels.x - core::Axis::Up * MousePixels.y;
    Viewer.Pose.Position = Viewer.Pose.Position.Translated(Direction * (Viewer.Controls.MoveSpeedMps * PanSecPerPixel));
}

void Runtime::OrbitViewerCamera(const core::WorldPosition64& Pivot, core::Vec2 MousePixels) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    const core::Quat Turned = TurnFreeCamera(Viewer.Pose, MousePixels * Viewer.Controls.LookTurnPerPixelRad);
    const glm::dquat Turn{Turned * glm::inverse(Viewer.Pose.Rotation)};
    Viewer.Pose.Position = Pivot.Translated(Turn * Viewer.Pose.Position.OffsetFrom(Pivot));
    Viewer.Pose.Rotation = Turned;
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec) {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    // Without the right button the Editor's own keys use W, E and R.
    const FreeCameraInput Wanted = ReadFreeCameraInput(
        Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
        Input,
        /*MovesOnlyWhileLooking=*/Viewer.Enabled || Self->SimulationPaused
    );
    if (Wanted.IsIdle()) {
        return;
    }
    if (Viewer.Enabled) {
        if (Viewer.Placed) {
            MoveFreeCamera(Viewer.Pose, Viewer.Controls, Wanted, DeltaSec);
        }
        return;
    }
    const world::World& World = Self->ActiveWorld;
    const world::EntityId Camera = world::ActiveCameraOf(World);
    const auto* const Current = World.TryGet<world::TransformComponent>(Camera);
    const auto* const Controls = World.TryGet<world::FreeFlyCameraComponent>(Camera);
    if (Current != nullptr && Controls != nullptr) {
        world::TransformComponent Pose = *Current;
        MoveFreeCamera(Pose, *Controls, Wanted, DeltaSec);
        Self->ActiveWorld.Set(Camera, Pose);
    }
}

}  // namespace plana::runtime
