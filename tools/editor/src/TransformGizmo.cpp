#include "TransformGizmo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>

namespace plana::editor {

namespace {

constexpr f32 AxisPixels = 90.0f;
constexpr f32 PlaneNear = 0.28f;
constexpr f32 PlaneFar = 0.50f;
constexpr f32 GrabPixels = 8.0f;
constexpr f32 CenterPixels = 10.0f;
constexpr f32 LinePixels = 3.0f;
constexpr f32 TipPixels = 12.0f;
// An axis pointing at the camera, or a plane seen from its edge, cannot be dragged.
constexpr f32 ShortestAxisPixels = 12.0f;
constexpr f32 EdgeOnPlane = 0.15f;
constexpr f32 SmallestScale = 0.01f;
constexpr usize RingPoints = 65;

// 0xAABBGGRR.
constexpr std::array<u32, 3> AxisColors = {0xFF4A4AEDu, 0xFF45C06Fu, 0xFFF08A3Au};
constexpr u32 CenterColor = 0xFFE6E6E6u;
constexpr u32 LitColor = 0xFF35D2FFu;
constexpr u32 PlaneAlpha = 0x70FFFFFFu;

constexpr std::array<GizmoHandle, 3> AxisHandles = {GizmoHandle::AxisX, GizmoHandle::AxisY, GizmoHandle::AxisZ};
constexpr std::array<GizmoHandle, 3> PlaneHandles = {GizmoHandle::PlaneX, GizmoHandle::PlaneY, GizmoHandle::PlaneZ};

using Axes = std::array<core::Vec3, 3>;

struct HandleAxis {
    bool IsPlane = false;
    usize Index = 0;
};

// Nothing for the middle.
std::optional<HandleAxis> AxisOf(GizmoHandle Handle) noexcept {
    switch (Handle) {
        case GizmoHandle::AxisX:
            return HandleAxis{.Index = 0};
        case GizmoHandle::AxisY:
            return HandleAxis{.Index = 1};
        case GizmoHandle::AxisZ:
            return HandleAxis{.Index = 2};
        case GizmoHandle::PlaneX:
            return HandleAxis{.IsPlane = true, .Index = 0};
        case GizmoHandle::PlaneY:
            return HandleAxis{.IsPlane = true, .Index = 1};
        case GizmoHandle::PlaneZ:
            return HandleAxis{.IsPlane = true, .Index = 2};
        case GizmoHandle::Center:
            return std::nullopt;
    }
    return std::nullopt;
}

Axes AxesOf(const GizmoPose& Pose, const GizmoSettings& Settings) noexcept {
    const Axes World = {core::Vec3{1.0f, 0.0f, 0.0f}, core::Vec3{0.0f, 1.0f, 0.0f}, core::Vec3{0.0f, 0.0f, 1.0f}};
    if (!Settings.LocalAxes && Settings.Mode != GizmoMode::Scale) {
        return World;
    }
    return {Pose.Rotation * World[0], Pose.Rotation * World[1], Pose.Rotation * World[2]};
}

core::Vec3 DirectionTo(const ViewportView& View, const core::WorldPosition64& Point) noexcept {
    if (View.Camera.Orthographic) {
        return glm::normalize(View.Camera.Forward);
    }
    return glm::normalize(core::Vec3{Point.OffsetFrom(View.Camera.WorldOrigin)});
}

// How far along the segment its point nearest to Point is, 0 to 1.
f32 NearestOnSegment(core::Vec2 Point, core::Vec2 From, core::Vec2 To) noexcept {
    const core::Vec2 Along = To - From;
    const f32 LengthSquared = glm::dot(Along, Along);
    return LengthSquared > 0.0f ? std::clamp(glm::dot(Point - From, Along) / LengthSquared, 0.0f, 1.0f) : 0.0f;
}

f32 DistanceToSegment(core::Vec2 Point, core::Vec2 From, core::Vec2 To) noexcept {
    return glm::distance(Point, glm::mix(From, To, NearestOnSegment(Point, From, To)));
}

f32 Cross(core::Vec2 A, core::Vec2 B) noexcept {
    return (A.x * B.y) - (A.y * B.x);
}

bool IsInsideQuad(core::Vec2 Point, std::span<const core::Vec2, 4> Quad) noexcept {
    bool AnyLeft = false;
    bool AnyRight = false;
    for (usize Index = 0; Index < 4; ++Index) {
        const f32 Side = Cross(Quad[(Index + 1) % 4] - Quad[Index], Point - Quad[Index]);
        AnyLeft = AnyLeft || Side > 0.0f;
        AnyRight = AnyRight || Side < 0.0f;
    }
    return AnyLeft != AnyRight;
}

// The handles' places on screen. Drawing and picking both read it, so what is seen is what is grabbed.
struct GizmoShape {
    core::Vec2 Center{0.0f, 0.0f};
    std::array<std::optional<core::Vec2>, 3> AxisTips{};
    std::array<std::optional<std::array<core::Vec2, 4>>, 3> Planes{};
    // The half of each rotation ring that faces the camera.
    struct RingPoint {
        core::Vec2 Pixels{0.0f, 0.0f};
        core::Vec3 Outward{0.0f, 0.0f, 0.0f};
        bool JoinsPrevious = false;
    };
    std::array<std::vector<RingPoint>, 3> Rings{};
};

std::vector<GizmoShape::RingPoint> MakeRing(
    const ViewportView& View,
    const GizmoPose& Pose,
    const Axes& Directions,
    usize Axis,
    f32 RadiusM
) {
    const core::Vec3 Toward = DirectionTo(View, Pose.Position);
    std::vector<GizmoShape::RingPoint> Ring;
    Ring.reserve(RingPoints);
    bool PreviousShown = false;
    for (usize Index = 0; Index < RingPoints; ++Index) {
        const f32 Angle = glm::two_pi<f32>() * static_cast<f32>(Index) / static_cast<f32>(RingPoints - 1);
        const core::Vec3 Outward =
            (Directions[(Axis + 1) % 3] * std::cos(Angle)) + (Directions[(Axis + 2) % 3] * std::sin(Angle));
        const std::optional<core::Vec2> Pixels = View.ToPixels(Pose.Position.Translated(Outward * RadiusM));
        const bool Shown = Pixels.has_value() && glm::dot(Outward, Toward) <= 0.02f;
        if (Shown) {
            Ring.push_back({.Pixels = *Pixels, .Outward = Outward, .JoinsPrevious = PreviousShown});
        }
        PreviousShown = Shown;
    }
    return Ring;
}

// Nothing when a corner is behind the camera.
std::optional<std::array<core::Vec2, 4>> FindCorners(
    const ViewportView& View,
    const core::WorldPosition64& Center,
    const std::array<core::Vec3, 4>& Offsets
) {
    std::array<core::Vec2, 4> Corners{};
    for (usize Index = 0; Index < Offsets.size(); ++Index) {
        const std::optional<core::Vec2> Pixels = View.ToPixels(Center.Translated(Offsets[Index]));
        if (!Pixels.has_value()) {
            return std::nullopt;
        }
        Corners[Index] = *Pixels;
    }
    return Corners;
}

// Nothing while the entity is behind the camera.
std::optional<GizmoShape> MakeShape(const ViewportView& View, const GizmoPose& Pose, const GizmoSettings& Settings) {
    const std::optional<core::Vec2> Center = View.ToPixels(Pose.Position);
    if (!Center.has_value()) {
        return std::nullopt;
    }
    GizmoShape Shape{.Center = *Center};
    const Axes Directions = AxesOf(Pose, Settings);
    const f32 LengthM = View.MetersPerPixelAt(Pose.Position) * AxisPixels;
    const core::Vec3 Toward = DirectionTo(View, Pose.Position);
    for (usize Axis = 0; Axis < 3; ++Axis) {
        if (Settings.Mode == GizmoMode::Rotate) {
            Shape.Rings[Axis] = MakeRing(View, Pose, Directions, Axis, LengthM);
            continue;
        }
        const std::optional<core::Vec2> Tip = View.ToPixels(Pose.Position.Translated(Directions[Axis] * LengthM));
        if (Tip.has_value() && glm::distance(*Tip, *Center) >= ShortestAxisPixels) {
            Shape.AxisTips[Axis] = Tip;
        }
        if (Settings.Mode != GizmoMode::Move || std::abs(glm::dot(Directions[Axis], Toward)) < EdgeOnPlane) {
            continue;
        }
        const core::Vec3 U = Directions[(Axis + 1) % 3] * LengthM;
        const core::Vec3 V = Directions[(Axis + 2) % 3] * LengthM;
        Shape.Planes[Axis] = FindCorners(
            View,
            Pose.Position,
            {
                (U * PlaneNear) + (V * PlaneNear),
                (U * PlaneFar) + (V * PlaneNear),
                (U * PlaneFar) + (V * PlaneFar),
                (U * PlaneNear) + (V * PlaneFar),
            }
        );
    }
    return Shape;
}

struct RingGrab {
    f32 Pixels = std::numeric_limits<f32>::max();
    core::Vec3 Outward{0.0f, 0.0f, 0.0f};
};

RingGrab FindNearestOnRing(std::span<const GizmoShape::RingPoint> Ring, core::Vec2 Pointer) noexcept {
    RingGrab Nearest;
    for (usize Index = 1; Index < Ring.size(); ++Index) {
        if (!Ring[Index].JoinsPrevious) {
            continue;
        }
        const GizmoShape::RingPoint& From = Ring[Index - 1];
        const GizmoShape::RingPoint& To = Ring[Index];
        const f32 Distance = DistanceToSegment(Pointer, From.Pixels, To.Pixels);
        if (Distance < Nearest.Pixels) {
            const f32 Along = NearestOnSegment(Pointer, From.Pixels, To.Pixels);
            Nearest = {.Pixels = Distance, .Outward = glm::normalize(glm::mix(From.Outward, To.Outward, Along))};
        }
    }
    return Nearest;
}

core::Vec2 UnitOr(core::Vec2 Vector, core::Vec2 Fallback) noexcept {
    const f32 Length = glm::length(Vector);
    return Length > 0.001f ? Vector / Length : Fallback;
}

f32 SnapTo(f32 Value, f32 Step) noexcept {
    return Step > 0.0f ? std::round(Value / Step) * Step : Value;
}

f64 SnapTo(f64 Value, f32 Step) noexcept {
    return Step > 0.0f ? std::round(Value / static_cast<f64>(Step)) * static_cast<f64>(Step) : Value;
}

// Where the ray passes closest to the line through Point, as a distance along the line.
std::optional<f64> FindAlongAxis(const WorldRay& Ray, const core::WorldPosition64& Point, const core::Vec3& Axis) {
    const core::DVec3 From = Ray.Origin.OffsetFrom(Point);
    const core::DVec3 Direction{Ray.Direction};
    const core::DVec3 Along{Axis};
    const f64 Facing = glm::dot(Along, Direction);
    const f64 Spread = 1.0 - (Facing * Facing);
    if (Spread < 1.0e-5) {
        return std::nullopt;
    }
    const f64 Distance = (glm::dot(Along, From) - (Facing * glm::dot(Direction, From))) / Spread;
    const bool InFront = (Distance * Facing) - glm::dot(Direction, From) > 0.0;
    return InFront ? std::optional(Distance) : std::nullopt;
}

std::optional<core::DVec3> FindOnPlane(
    const WorldRay& Ray,
    const core::WorldPosition64& Point,
    const core::Vec3& Normal
) {
    const core::DVec3 From = Ray.Origin.OffsetFrom(Point);
    const core::DVec3 Direction{Ray.Direction};
    const core::DVec3 Up{Normal};
    const f64 Facing = glm::dot(Up, Direction);
    if (std::abs(Facing) < 1.0e-4) {
        return std::nullopt;
    }
    const f64 Distance = -glm::dot(Up, From) / Facing;
    return Distance > 0.0 ? std::optional(From + (Direction * Distance)) : std::nullopt;
}

// Triangles with edges that fade over a pixel.
class ShapePainter {
public:
    explicit ShapePainter(core::UiDrawList& InOut)
        : Out(InOut)
        , FirstVertex(InOut.Vertices.size())
        , FirstIndex(InOut.Indices.size()) {}

    void AddLine(core::Vec2 From, core::Vec2 To, f32 Width, u32 Color) {
        const core::Vec2 Along = UnitOr(To - From, {1.0f, 0.0f});
        const core::Vec2 Side = core::Vec2{-Along.y, Along.x} * (Width * 0.5f);
        AddConvex(std::array{From + Side, To + Side, To - Side, From - Side}, Color);
    }

    void AddConvex(std::span<const core::Vec2> Points, u32 Color) {
        const auto Base = static_cast<u32>(Out.Vertices.size() - FirstVertex);
        const auto Count = static_cast<u32>(Points.size());
        core::Vec2 Middle{0.0f, 0.0f};
        for (const core::Vec2 Point : Points) {
            Middle += Point / static_cast<f32>(Count);
        }
        for (const core::Vec2 Point : Points) {
            const core::Vec2 Outward = UnitOr(Point - Middle, {0.0f, 0.0f});
            Out.Vertices.push_back({.Position = Point, .ColorRgba8 = Color});
            Out.Vertices.push_back({.Position = Point + Outward, .ColorRgba8 = Color & 0x00FFFFFFu});
        }
        for (u32 Index = 0; Index < Count; ++Index) {
            const u32 Inner = Base + (2 * Index);
            const u32 NextInner = Base + (2 * ((Index + 1) % Count));
            if (Index >= 2) {
                Out.Indices.insert(Out.Indices.end(), {Base, Inner - 2, Inner});
            }
            Out.Indices.insert(Out.Indices.end(), {Inner, Inner + 1, NextInner, NextInner, Inner + 1, NextInner + 1});
        }
    }

    void Finish(const core::UiScissor& Scissor) {
        if (Out.Indices.size() == FirstIndex) {
            return;
        }
        Out.Commands.push_back(
            core::UiDrawCommand{
                .FirstIndex = static_cast<u32>(FirstIndex),
                .IndexCount = static_cast<u32>(Out.Indices.size() - FirstIndex),
                .VertexOffset = static_cast<i32>(FirstVertex),
                .Scissor = Scissor,
            }
        );
    }

private:
    core::UiDrawList& Out;
    usize FirstVertex;
    usize FirstIndex;
};

std::array<core::Vec2, 4> MakeSquare(core::Vec2 Center, f32 HalfSize) noexcept {
    return {
        Center + core::Vec2{-HalfSize, -HalfSize},
        Center + core::Vec2{HalfSize, -HalfSize},
        Center + core::Vec2{HalfSize, HalfSize},
        Center + core::Vec2{-HalfSize, HalfSize},
    };
}

void DrawAxis(ShapePainter& Painter, core::Vec2 Center, core::Vec2 Tip, GizmoMode Mode, u32 Color) {
    const core::Vec2 Along = UnitOr(Tip - Center, {1.0f, 0.0f});
    const core::Vec2 Side{-Along.y, Along.x};
    Painter.AddLine(Center + (Along * CenterPixels), Tip, LinePixels, Color);
    if (Mode == GizmoMode::Scale) {
        Painter.AddConvex(MakeSquare(Tip, TipPixels * 0.45f), Color);
    } else {
        const core::Vec2 Base = Tip - (Along * TipPixels * 0.5f);
        Painter.AddConvex(
            std::array{
                Tip + (Along * TipPixels),
                Base + (Side * TipPixels * 0.5f),
                Base - (Side * TipPixels * 0.5f),
            },
            Color
        );
    }
}

}  // namespace

std::optional<GizmoHandle> TransformGizmo::FindHandle(
    const ViewportView& View,
    const GizmoPose& Pose,
    const GizmoSettings& Settings,
    core::Vec2 Pointer
) {
    const std::optional<GizmoShape> Shape = MakeShape(View, Pose, Settings);
    if (!Shape.has_value()) {
        return std::nullopt;
    }
    if (Settings.Mode != GizmoMode::Rotate && glm::distance(Pointer, Shape->Center) <= CenterPixels) {
        return GizmoHandle::Center;
    }
    std::optional<GizmoHandle> Found;
    f32 Nearest = GrabPixels;
    for (usize Axis = 0; Axis < 3; ++Axis) {
        f32 Distance = FindNearestOnRing(Shape->Rings[Axis], Pointer).Pixels;
        if (const std::optional<core::Vec2>& Tip = Shape->AxisTips[Axis]; Tip.has_value()) {
            const core::Vec2 Along = UnitOr(*Tip - Shape->Center, {1.0f, 0.0f});
            Distance = DistanceToSegment(Pointer, Shape->Center, *Tip + (Along * TipPixels));
        }
        if (Distance < Nearest) {
            Nearest = Distance;
            Found = AxisHandles[Axis];
        }
    }
    for (usize Axis = 0; Axis < 3 && !Found.has_value(); ++Axis) {
        const auto& Plane = Shape->Planes[Axis];
        if (Plane.has_value() && IsInsideQuad(Pointer, *Plane)) {
            Found = PlaneHandles[Axis];
        }
    }
    return Found;
}

void TransformGizmo::Draw(
    core::UiDrawList& Out,
    const ViewportView& View,
    const GizmoPose& Pose,
    const GizmoSettings& Settings,
    std::optional<GizmoHandle> Lit
) {
    const std::optional<GizmoShape> Shape = MakeShape(View, Pose, Settings);
    if (!Shape.has_value()) {
        return;
    }
    ShapePainter Painter(Out);
    for (usize Axis = 0; Axis < 3; ++Axis) {
        if (const auto& Plane = Shape->Planes[Axis]; Plane.has_value()) {
            const u32 Color = Lit == PlaneHandles[Axis] ? LitColor : AxisColors[Axis];
            Painter.AddConvex(*Plane, Color & PlaneAlpha);
        }
    }
    for (usize Axis = 0; Axis < 3; ++Axis) {
        const u32 Color = Lit == AxisHandles[Axis] ? LitColor : AxisColors[Axis];
        const std::vector<GizmoShape::RingPoint>& Ring = Shape->Rings[Axis];
        for (usize Index = 1; Index < Ring.size(); ++Index) {
            if (Ring[Index].JoinsPrevious) {
                Painter.AddLine(Ring[Index - 1].Pixels, Ring[Index].Pixels, LinePixels, Color);
            }
        }
        if (const std::optional<core::Vec2>& Tip = Shape->AxisTips[Axis]; Tip.has_value()) {
            DrawAxis(Painter, Shape->Center, *Tip, Settings.Mode, Color);
        }
    }
    if (Settings.Mode != GizmoMode::Rotate) {
        const u32 Color = Lit == GizmoHandle::Center ? LitColor : CenterColor;
        Painter.AddConvex(MakeSquare(Shape->Center, CenterPixels * 0.5f), Color);
    }
    Painter.Finish(
        core::UiScissor{
            .X = static_cast<i32>(View.MinPixels.x),
            .Y = static_cast<i32>(View.MinPixels.y),
            .Width = static_cast<u32>(View.SizePixels.x),
            .Height = static_cast<u32>(View.SizePixels.y),
        }
    );
}

void TransformGizmo::BeginDrag(
    const ViewportView& View,
    const GizmoPose& Pose,
    const GizmoSettings& Settings,
    GizmoHandle Handle,
    core::Vec2 Pointer
) {
    Dragged = Drag{.Settings = Settings, .Handle = Handle, .Start = Pose, .StartPointer = Pointer};
    const std::optional<GizmoShape> Shape = MakeShape(View, Pose, Settings);
    const std::optional<HandleAxis> Axis = AxisOf(Handle);
    if (!Shape.has_value() || Settings.Mode == GizmoMode::Move) {
        return;
    }
    if (!Axis.has_value()) {
        Dragged->ScreenDirection = glm::normalize(core::Vec2{1.0f, -1.0f});
    } else if (Settings.Mode == GizmoMode::Scale) {
        const core::Vec2 Tip = Shape->AxisTips[Axis->Index].value_or(Shape->Center);
        Dragged->ScreenDirection = UnitOr(Tip - Shape->Center, {1.0f, 0.0f});
    } else {
        const RingGrab Grab = FindNearestOnRing(Shape->Rings[Axis->Index], Pointer);
        const f32 RadiusM = View.MetersPerPixelAt(Pose.Position) * AxisPixels;
        const core::Vec3 Tangent = glm::cross(AxesOf(Pose, Settings)[Axis->Index], Grab.Outward);
        const core::WorldPosition64 Grabbed = Pose.Position.Translated(Grab.Outward * RadiusM);
        const std::optional<core::Vec2> From = View.ToPixels(Grabbed);
        const std::optional<core::Vec2> To = View.ToPixels(Grabbed.Translated(Tangent * (RadiusM * 0.1f)));
        if (From.has_value() && To.has_value()) {
            Dragged->ScreenDirection = UnitOr(*To - *From, {1.0f, 0.0f});
        }
    }
}

void TransformGizmo::EndDrag() noexcept {
    Dragged.reset();
}

std::optional<GizmoHandle> TransformGizmo::GetDraggedHandle() const noexcept {
    return Dragged.has_value() ? std::optional(Dragged->Handle) : std::nullopt;
}

std::optional<GizmoPose> TransformGizmo::DragTo(
    const ViewportView& View,
    core::Vec2 Pointer,
    const GizmoSnap& Snap
) const {
    if (!Dragged.has_value()) {
        return std::nullopt;
    }
    GizmoPose Pose = Dragged->Start;
    const std::optional<HandleAxis> Handle = AxisOf(Dragged->Handle);
    const Axes Directions = AxesOf(Pose, Dragged->Settings);
    const f32 Amount = glm::dot(Pointer - Dragged->StartPointer, Dragged->ScreenDirection) / AxisPixels;
    switch (Dragged->Settings.Mode) {
        case GizmoMode::Move: {
            const WorldRay From = View.RayThrough(Dragged->StartPointer);
            const WorldRay To = View.RayThrough(Pointer);
            if (Handle.has_value() && !Handle->IsPlane) {
                const core::Vec3 Axis = Directions[Handle->Index];
                const std::optional<f64> Start = FindAlongAxis(From, Pose.Position, Axis);
                const std::optional<f64> Now = FindAlongAxis(To, Pose.Position, Axis);
                if (!Start.has_value() || !Now.has_value()) {
                    return std::nullopt;
                }
                Pose.Position = Pose.Position.Translated(core::DVec3{Axis} * SnapTo(*Now - *Start, Snap.MoveM));
                return Pose;
            }
            const core::Vec3 Normal =
                Handle.has_value() ? Directions[Handle->Index] : glm::normalize(View.Camera.Forward);
            const std::optional<core::DVec3> Start = FindOnPlane(From, Pose.Position, Normal);
            const std::optional<core::DVec3> Now = FindOnPlane(To, Pose.Position, Normal);
            if (!Start.has_value() || !Now.has_value()) {
                return std::nullopt;
            }
            for (const core::Vec3& Axis : Directions) {
                const core::DVec3 Along{Axis};
                Pose.Position = Pose.Position.Translated(Along * SnapTo(glm::dot(*Now - *Start, Along), Snap.MoveM));
            }
            return Pose;
        }
        case GizmoMode::Rotate: {
            if (!Handle.has_value()) {
                return std::nullopt;
            }
            const f32 Angle = SnapTo(Amount, core::ToRadians(Snap.Rotate).Value);
            Pose.Rotation = glm::normalize(glm::angleAxis(Angle, Directions[Handle->Index]) * Pose.Rotation);
            return Pose;
        }
        case GizmoMode::Scale: {
            const f32 Factor = std::max({SnapTo(1.0f + Amount, Snap.Scale), Snap.Scale, SmallestScale});
            if (Handle.has_value()) {
                Pose.Scale[static_cast<i32>(Handle->Index)] *= Factor;
            } else {
                Pose.Scale *= Factor;
            }
            return Pose;
        }
    }
    return std::nullopt;
}

}  // namespace plana::editor
