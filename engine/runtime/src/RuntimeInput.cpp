#include <optional>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/gameplay/Player.h"
#include "plana/render/CameraData.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/DrawPose.h"

namespace plana::runtime {

void Runtime::Impl::InputLatch::Reset() noexcept {
    KeyTransitions.ClearKeyTransitions();
    ScrollDelta = 0.0f;
    RigLookDelta = core::Vec2{0.0f, 0.0f};
}

void Runtime::Impl::InputLatch::Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept {
    KeyTransitions.AddKeyTransitions(Input);
    ScrollDelta += Input.ScrollDelta;
    if (LatchRigLook) {
        RigLookDelta += Input.LookDelta;
    }
}

core::Vec2 Runtime::Impl::InputLatch::ConsumeInto(platform::InputFrame& TickInput) noexcept {
    TickInput.ClearKeyTransitions();
    TickInput.AddKeyTransitions(KeyTransitions);
    TickInput.ScrollDelta = ScrollDelta;
    const core::Vec2 ConsumedRigLook = RigLookDelta;
    Reset();
    return ConsumedRigLook;
}

core::StringId Runtime::GetInputContext() const {
    return gameplay::InputContextOf(Self->ActiveWorld, 0u);
}

void Runtime::SetGameViewArea(const std::optional<GameViewArea>& Area) noexcept {
    Self->ViewArea = Area;
}

core::Vec2 Runtime::GetDisplaySizePixels() const noexcept {
    if (const render::Renderer* const Renderer = Self->RendererLayer.get(); Renderer != nullptr) {
        return core::Vec2{
            static_cast<f32>(Renderer->GetTargetWidth()),
            static_cast<f32>(Renderer->GetTargetHeight())
        };
    }
    return core::Vec2{
        static_cast<f32>(Self->PlatformLayer.GetWindowWidth()),
        static_cast<f32>(Self->PlatformLayer.GetWindowHeight())
    };
}

core::Vec2 Runtime::GetGameViewSizePixels() const noexcept {
    if (const render::Renderer* const Renderer = Self->RendererLayer.get(); Renderer != nullptr) {
        return core::Vec2{
            static_cast<f32>(Renderer->GetViewportWidth()),
            static_cast<f32>(Renderer->GetViewportHeight())
        };
    }
    return core::Vec2{
        static_cast<f32>(Self->PlatformLayer.GetWindowWidth()),
        static_cast<f32>(Self->PlatformLayer.GetWindowHeight())
    };
}

namespace {

struct WindowRect {
    core::Vec2 Min{0.0f, 0.0f};
    core::Vec2 Size{0.0f, 0.0f};
};

[[nodiscard]] WindowRect PlaceInWindow(const GameViewArea& Area, const platform::Platform& Window) {
    const core::Vec2 WindowSize{static_cast<f32>(Window.GetWindowWidth()), static_cast<f32>(Window.GetWindowHeight())};
    return WindowRect{.Min = Area.Min * WindowSize, .Size = Area.Size * WindowSize};
}

}  // namespace

core::Vec2 Runtime::GameViewToWindow(core::Vec2 ViewPixels) const noexcept {
    const WindowRect Rect = PlaceInWindow(Self->ViewArea.value_or(GameViewArea{}), Self->PlatformLayer);
    return Rect.Min + (ViewPixels * (Rect.Size / glm::max(GetGameViewSizePixels(), core::Vec2{1.0f, 1.0f})));
}

std::optional<core::Vec2> Runtime::FindPointerInGameView(const platform::InputFrame& Input) const noexcept {
    const bool PointerHidden = Self->PlatformLayer.IsMouseLocked() && !Input.ForGame;
    if (!Input.PointerPosition.has_value() || !Self->ViewArea.has_value() || PointerHidden) {
        return std::nullopt;
    }
    const WindowRect Rect = PlaceInWindow(*Self->ViewArea, Self->PlatformLayer);
    if (Rect.Size.x <= 0.0f || Rect.Size.y <= 0.0f) {
        return std::nullopt;
    }
    return (*Input.PointerPosition - Rect.Min) * (GetGameViewSizePixels() / Rect.Size);
}

// The camera of the last drawn frame: the one the player aimed with. Needs no renderer.
std::optional<render::CameraData> Runtime::FindDrawnCamera() const {
    const auto* const Drawn = std::as_const(Self->ActiveWorld).TryGetResource<world::DrawnCamera>();
    if (Drawn == nullptr || !Self->ActiveWorld.IsAlive(Drawn->Entity)) {
        return std::nullopt;
    }
    const core::Vec2 ViewSize = GetGameViewSizePixels();
    return render_extract::MakeCameraData(*Drawn, ViewSize.x / ViewSize.y);
}

std::optional<platform::PointerState> Runtime::FindPointer(const platform::InputFrame& Input) const {
    if (Self->ViewerCamera.Enabled || (Self->SimulationInputSuppressed && !Input.ForGame)) {
        return std::nullopt;
    }
    const std::optional<core::Vec2> Pixels = FindPointerInGameView(Input);
    const core::Vec2 ViewSize = GetGameViewSizePixels();
    if (!Pixels.has_value() || Pixels->x < 0.0f || Pixels->y < 0.0f || Pixels->x >= ViewSize.x ||
        Pixels->y >= ViewSize.y) {
        return std::nullopt;
    }
    const std::optional<render::CameraData> Camera = FindDrawnCamera();
    if (!Camera.has_value()) {
        return std::nullopt;
    }
    const core::Vec2 Uv = *Pixels / ViewSize;
    const render::ViewRay Ray = Camera->ComputeViewRay((Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f));
    return platform::PointerState{
        .Pixels = *Pixels,
        .RayOrigin = Camera->WorldOrigin.Translated(core::DVec3{Ray.OriginOffset}),
        .RayDirection = Ray.Direction,
        .OverUi = Self->PointerOverUi,
    };
}

}  // namespace plana::runtime
