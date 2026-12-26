#pragma once

#include <optional>

#include "ViewportView.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"

namespace plana::editor {

enum class GizmoMode : u8 { Move, Rotate, Scale };

// The part of the gizmo under the pointer: one axis, the plane across one axis (PlaneX moves along Y and Z), or its
// middle (moves facing the camera, scales every axis).
enum class GizmoHandle : u8 { AxisX, AxisY, AxisZ, PlaneX, PlaneY, PlaneZ, Center };

// What the gizmo moves, in world space.
struct GizmoPose {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    // What a drag multiplied the scale by.
    core::Vec3 Growth{1.0f, 1.0f, 1.0f};
};

// The steps a drag moves in; 0 moves freely.
struct GizmoSnap {
    f32 MoveM = 0.0f;
    core::Degrees Rotate{0.0f};
    f32 Scale = 0.0f;
};

struct GizmoSettings {
    GizmoMode Mode = GizmoMode::Move;
    // The handles follow the entity's own axes instead of the world's. Scale always does.
    bool LocalAxes = false;
};

// The move, rotate and scale handles over the selected entity, the same size on screen at any distance. It only does
// the math: EditorSession gives it the pointer and sends the pose it returns as an entity_patch.
class TransformGizmo {
public:
    [[nodiscard]] static std::optional<GizmoHandle> FindHandle(
        const ViewportView& View,
        const GizmoPose& Pose,
        const GizmoSettings& Settings,
        core::Vec2 Pointer
    );
    static void Draw(
        core::UiDrawList& Out,
        const ViewportView& View,
        const GizmoPose& Pose,
        const GizmoSettings& Settings,
        std::optional<GizmoHandle> Lit
    );

    void BeginDrag(
        const ViewportView& View,
        const GizmoPose& Pose,
        const GizmoSettings& Settings,
        GizmoHandle Handle,
        core::Vec2 Pointer
    );
    void EndDrag() noexcept;
    [[nodiscard]] std::optional<GizmoHandle> TryGetDraggedHandle() const noexcept;
    // The pose for the pointer's place now, always from the pose the drag began with, so rounding never adds up.
    // Nothing until the pointer left the spot it pressed, so a click changes nothing, and nothing where the pointer
    // points at no place along the handle, such as above the horizon.
    [[nodiscard]] std::optional<GizmoPose> DragTo(const ViewportView& View, core::Vec2 Pointer, const GizmoSnap& Snap);

private:
    struct Drag {
        GizmoSettings Settings{};
        GizmoHandle Handle = GizmoHandle::Center;
        GizmoPose Start{};
        core::Vec2 StartPointer{0.0f, 0.0f};
        // Where the ring was grabbed, from its middle; nothing for one seen from its edge, which ScreenDirection turns.
        std::optional<core::DVec3> Grabbed;
        // How far the drag has turned, over whole turns too.
        f64 TurnedRad = 0.0;
        // The way on screen that turns or grows the entity, one unit long.
        core::Vec2 ScreenDirection{1.0f, 0.0f};
        bool Moved = false;
    };
    std::optional<Drag> Dragged;
};

}  // namespace plana::editor
