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
constexpr f32 FocusFromAbovePitchDeg = -15.0f;

// What a view along an axis shows does not depend on how far away it stands.
constexpr f32 AxisViewDistanceM = 50.0f;
constexpr f32 AxisZoomPerWheelStep = 1.15f;
constexpr f32 SmallestAxisViewM = 0.1f;
constexpr f32 LargestAxisViewM = 2000.0f;

// How much of the world a perspective view shows from top to bottom that far away.
[[nodiscard]] f32 FindViewHeight(const world::ProjectionComponent& Lens, f32 DistanceM) noexcept {
    return 2.0f * DistanceM * std::tan(0.5f * core::ToRadians(Lens.FovYDeg).Value);
}

// Stands where the perspective view shows the middle as large as the view along an axis did.
void EndAxisView(render_extract::ViewerCameraState& Viewer) noexcept {
    if (Viewer.Lens.Kind == world::ProjectionKind::Perspective) {
        return;
    }
    const f32 DistanceM = Viewer.Lens.OrthographicHeightM / FindViewHeight(Viewer.Lens, 1.0f);
    Viewer.Lens.Kind = world::ProjectionKind::Perspective;
    Viewer.Pose.Position = Viewer.Pose.Position.Translated(Viewer.Pose.GetForward() * (AxisViewDistanceM - DistanceM));
    ++Viewer.CutSerial;
}

struct FreeFlyCameraInput {
    core::Vec2 Move{0.0f, 0.0f};
    f32 Climb = 0.0f;
    core::Vec2 LookPixels{0.0f, 0.0f};
    bool Fast = false;

    [[nodiscard]] bool IsIdle() const noexcept {
        return Move == core::Vec2{0.0f, 0.0f} && Climb == 0.0f && LookPixels == core::Vec2{0.0f, 0.0f};
    }
};

[[nodiscard]] FreeFlyCameraInput ReadFreeCameraInput(
    const platform::InputBindingsParams& Bindings,
    const platform::InputFrame& Input,
    bool MovesOnlyWhileLooking
) {
    const auto IsDown = [&](core::StringId Action) {
        return platform::InputActionMap::IsContextActionDown(
            Bindings,
            platform::FreeFlyCameraInputContext,
            Action,
            Input
        );
    };
    FreeFlyCameraInput Out{.Fast = IsDown("fly_fast"_id)};
    const bool Looking = IsDown("fly_look"_id);
    if (Looking) {
        Out.LookPixels = Input.LookDelta;
        Out.Climb = (IsDown("fly_up"_id) ? 1.0f : 0.0f) - (IsDown("fly_down"_id) ? 1.0f : 0.0f);
    }
    if (Looking || !MovesOnlyWhileLooking) {
        Out.Move =
            platform::InputActionMap::EvaluateContextMoveVector(Bindings, platform::FreeFlyCameraInputContext, Input);
    }
    return Out;
}

[[nodiscard]] core::Quat TurnFreeCamera(const world::TransformComponent& Pose, core::Vec2 TurnRad) {
    constexpr f32 MaxPitchRad = glm::radians(89.0f);
    const core::Vec3 Forward = Pose.GetForward();
    const core::Vec3 Right = Pose.GetRight();
    const bool LooksStraightUpOrDown = glm::length(core::Vec2{Forward.x, Forward.z}) <= 1e-3f;
    const f32 YawRad = LooksStraightUpOrDown ? std::atan2(-Right.z, Right.x) : core::YawRadOf(Forward);
    const f32 PitchRad = std::asin(std::clamp(Forward.y, -1.0f, 1.0f));
    return glm::normalize(
        glm::angleAxis(YawRad - TurnRad.x, core::Axis::Up) *
        glm::angleAxis(std::clamp(PitchRad - TurnRad.y, -MaxPitchRad, MaxPitchRad), core::Axis::Right)
    );
}

void MoveFreeFlyCamera(
    world::TransformComponent& InOutPose,
    const world::FreeFlyCameraComponent& Controls,
    const FreeFlyCameraInput& Input,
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

world::EntityId Runtime::Impl::UpdateActiveCamera() {
    return world::UpdateActiveCamera(ActiveWorld);
}

world::ProjectionComponent Runtime::Impl::FindGameLens() const {
    const world::World& World = ActiveWorld;
    const auto* const Projection = World.TryGet<world::ProjectionComponent>(world::ActiveCameraOf(World));
    world::ProjectionComponent Lens = Projection != nullptr ? *Projection : world::ProjectionComponent{};
    Lens.Kind = world::ProjectionKind::Perspective;
    return Lens;
}

void Runtime::PlaceViewerCamera(const core::WorldPosition64& Position, const core::Quat& Rotation) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    Viewer.Pose.Position = Position;
    Viewer.Pose.Rotation = Rotation;
    Viewer.Lens = {};
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    const f32 HalfFovY = 0.5f * core::ToRadians(Viewer.Lens.FovYDeg).Value;
    const render::Renderer* const View = Self->RendererLayer.get();
    const f32 Aspect = View != nullptr && View->GetViewportHeight() > 0u
        ? static_cast<f32>(View->GetViewportWidth()) / static_cast<f32>(View->GetViewportHeight())
        : 1.0f;
    const f32 HalfNarrow = std::min(HalfFovY, std::atan(std::tan(HalfFovY) * Aspect));
    const f32 DistanceM = std::max(RadiusM, MinFocusRadiusM) / std::sin(HalfNarrow);
    Viewer.Placed = true;
    ++Viewer.CutSerial;
    if (Viewer.Lens.Kind == world::ProjectionKind::Orthographic) {
        Viewer.Lens.OrthographicHeightM = 2.0f * std::max(RadiusM, MinFocusRadiusM) / std::min(Aspect, 1.0f);
        Viewer.Pose.Position = Center.Translated(-Viewer.Pose.GetForward() * AxisViewDistanceM);
        return;
    }
    Viewer.Lens.FarPlaneM = std::max(world::ProjectionComponent{}.FarPlaneM, 2.0f * (DistanceM + RadiusM));
    if (Viewer.Pose.GetForward().y > 0.0f && Viewer.Pose.Position.Y > Center.Y) {
        // Backing off along a view that looks up would go through the floor the thing stands on.
        const core::Vec3 Euler = core::PitchYawRollDegOf(Viewer.Pose.Rotation);
        Viewer.Pose.Rotation = core::QuatFromPitchYawRollDeg({FocusFromAbovePitchDeg, Euler.y, 0.0f});
    }
    Viewer.Pose.Position = Center.Translated(-Viewer.Pose.GetForward() * DistanceM);
}

void Runtime::ViewAlong(const core::Vec3& Direction, const core::WorldPosition64& Pivot) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    if (Viewer.Lens.Kind == world::ProjectionKind::Perspective) {
        const auto DistanceM = static_cast<f32>(std::max(Viewer.Pose.Position.DistanceTo(Pivot), 1.0));
        Viewer.Lens.OrthographicHeightM = FindViewHeight(Viewer.Lens, DistanceM);
        Viewer.Lens.Kind = world::ProjectionKind::Orthographic;
    }
    const core::Vec3 Up = std::abs(Direction.y) > 0.5f ? core::Axis::Forward : core::Axis::Up;
    Viewer.Pose.Rotation = glm::quatLookAtRH(Direction, Up);
    Viewer.Pose.Position = Pivot.Translated(-Direction * AxisViewDistanceM);
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

void Runtime::ViewInPerspective() noexcept {
    EndAxisView(Self->ViewerCamera);
}

void Runtime::ZoomViewerCamera(f32 WheelSteps) noexcept {
    world::ProjectionComponent& Lens = Self->ViewerCamera.Lens;
    if (Lens.Kind == world::ProjectionKind::Orthographic) {
        Lens.OrthographicHeightM = std::clamp(
            Lens.OrthographicHeightM * std::pow(AxisZoomPerWheelStep, -WheelSteps),
            SmallestAxisViewM,
            LargestAxisViewM
        );
        return;
    }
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
    const bool OnAxis = Viewer.Lens.Kind == world::ProjectionKind::Orthographic;
    const core::Vec3 Up = OnAxis ? Viewer.Pose.GetUp() : core::Axis::Up;
    const render::Renderer* const View = Self->RendererLayer.get();
    const f32 HeightPixels = View != nullptr ? static_cast<f32>(std::max(View->GetViewportHeight(), 1u)) : 1.0f;
    const f32 MetersPerPixel =
        OnAxis ? Viewer.Lens.OrthographicHeightM / HeightPixels : Viewer.Controls.MoveSpeedMps * PanSecPerPixel;
    const core::Vec3 Direction = Viewer.Pose.GetRight() * MousePixels.x - Up * MousePixels.y;
    Viewer.Pose.Position = Viewer.Pose.Position.Translated(Direction * MetersPerPixel);
}

void Runtime::OrbitViewerCamera(const core::WorldPosition64& Pivot, core::Vec2 MousePixels) noexcept {
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    if (MousePixels == core::Vec2{0.0f, 0.0f}) {
        return;
    }
    EndAxisView(Viewer);
    const core::Quat Turned = TurnFreeCamera(Viewer.Pose, MousePixels * Viewer.Controls.LookTurnPerPixelRad);
    const glm::dquat Turn{Turned * glm::inverse(Viewer.Pose.Rotation)};
    Viewer.Pose.Position = Pivot.Translated(Turn * Viewer.Pose.Position.OffsetFrom(Pivot));
    Viewer.Pose.Rotation = Turned;
}

void Runtime::Impl::ApplyFreeFlyCameraInput(const platform::InputFrame& Input, f64 DeltaSec) {
    render_extract::ViewerCameraState& Viewer = ViewerCamera;
    // Without the right button the Editor's own keys use W, E and R.
    const FreeFlyCameraInput Wanted = ReadFreeCameraInput(
        ActiveWorld.GetTuning<platform::InputBindingsParams>(),
        Input,
        /*MovesOnlyWhileLooking=*/Viewer.Enabled || SimulationPaused
    );
    if (Wanted.IsIdle()) {
        return;
    }
    if (Viewer.Enabled) {
        if (Viewer.Placed) {
            if (Wanted.LookPixels != core::Vec2{0.0f, 0.0f}) {
                EndAxisView(Viewer);
            }
            MoveFreeFlyCamera(Viewer.Pose, Viewer.Controls, Wanted, DeltaSec);
        }
        return;
    }
    const world::World& World = ActiveWorld;
    const world::EntityId Camera = world::ActiveCameraOf(World);
    const auto* const Current = World.TryGet<world::TransformComponent>(Camera);
    const auto* const Controls = World.TryGet<world::FreeFlyCameraComponent>(Camera);
    if (Current != nullptr && Controls != nullptr) {
        world::TransformComponent Pose = *Current;
        MoveFreeFlyCamera(Pose, *Controls, Wanted, DeltaSec);
        ActiveWorld.Set(Camera, Pose);
    }
}

}  // namespace plana::runtime
