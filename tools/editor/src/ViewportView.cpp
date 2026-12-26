#include "ViewportView.h"

#include <algorithm>

#include "ShapePainter.h"

namespace plana::editor {

std::optional<core::Vec2> ViewportView::ToPixels(const core::WorldPosition64& Point) const noexcept {
    const core::Vec3 Offset{Point.OffsetFrom(Camera.WorldOrigin)};
    const core::Vec4 Clip = Camera.ComputeCameraRelativeViewProj() * core::Vec4{Offset, 1.0f};
    if (!(Clip.w > 0.0f) || Clip.z < 0.0f) {
        return std::nullopt;
    }
    const core::Vec2 Ndc{Clip.x / Clip.w, Clip.y / Clip.w};
    return MinPixels + (core::Vec2{Ndc.x + 1.0f, 1.0f - Ndc.y} * 0.5f * SizePixels);
}

WorldRay ViewportView::RayThrough(core::Vec2 Pixels) const noexcept {
    const core::Vec2 Uv = (Pixels - MinPixels) / SizePixels;
    const render::ViewRay Ray = Camera.ComputeViewRay((Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f));
    return {.Origin = Camera.WorldOrigin.Translated(Ray.OriginOffset), .Direction = Ray.Direction};
}

f32 ViewportView::MetersPerPixelAt(const core::WorldPosition64& Point) const noexcept {
    const core::Vec3 Offset{Point.OffsetFrom(Camera.WorldOrigin)};
    const f32 Depth = std::max(Camera.NearPlane, glm::dot(Offset, glm::normalize(Camera.Forward)));
    const render::ViewShape Shape = Camera.ComputeViewShape();
    return 2.0f * (Shape.HalfOffset.y + (Shape.HalfSlope.y * Depth)) / SizePixels.y;
}

void PaintOnView(
    core::UiDrawList& Out,
    const ViewportView& View,
    const std::function<void(ShapePainter& Painter)>& Paint
) {
    core::UiDrawCommand Command{
        .FirstIndex = static_cast<u32>(Out.Indices.size()),
        .VertexOffset = static_cast<i32>(Out.Vertices.size()),
        .Scissor = {
            .X = static_cast<i32>(View.MinPixels.x),
            .Y = static_cast<i32>(View.MinPixels.y),
            .Width = static_cast<u32>(View.SizePixels.x),
            .Height = static_cast<u32>(View.SizePixels.y),
        },
    };
    ShapePainter Painter(Out.Vertices, Out.Indices);
    Paint(Painter);
    Command.IndexCount = static_cast<u32>(Out.Indices.size()) - Command.FirstIndex;
    if (Command.IndexCount > 0u) {
        Out.Commands.push_back(Command);
    }
}

}  // namespace plana::editor
