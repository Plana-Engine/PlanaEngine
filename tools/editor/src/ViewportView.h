#pragma once

#include <optional>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/CameraData.h"

namespace plana::editor {

struct WorldRay {
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Direction = core::Axis::Forward;
};

// The 3D view as drawn on the Editor's screen: its camera and its place in display pixels.
struct ViewportView {
    render::CameraData Camera{};
    core::Vec2 MinPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{1.0f, 1.0f};

    // Nothing for a point behind the camera.
    [[nodiscard]] std::optional<core::Vec2> ToPixels(const core::WorldPosition64& Point) const noexcept;
    [[nodiscard]] WorldRay RayThrough(core::Vec2 Pixels) const noexcept;
    // How long a line facing the camera is at Point to cover one pixel.
    [[nodiscard]] f32 MetersPerPixelAt(const core::WorldPosition64& Point) const noexcept;
};

}  // namespace plana::editor
