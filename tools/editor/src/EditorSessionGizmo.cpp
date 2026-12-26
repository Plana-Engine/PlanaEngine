#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "EntitySelection.h"
#include "ViewportPicking.h"
#include "plana/render/Renderer.h"
#include "plana/world/Components.h"

namespace plana::editor {

namespace {

core::Json ToJsonArray(const core::Vec3& Value) {
    return core::Json{RoundForSaving(Value.x), RoundForSaving(Value.y), RoundForSaving(Value.z)};
}

core::Mat3 RotationAndScale(const core::Quat& Rotation, const core::Vec3& Scale) noexcept {
    core::Mat3 Matrix = glm::mat3_cast(Rotation);
    Matrix[0] *= Scale.x;
    Matrix[1] *= Scale.y;
    Matrix[2] *= Scale.z;
    return Matrix;
}

// Out of a scale of 0 no factor leads, so there the factor counts from 1.
core::Vec3 Grow(core::Vec3 Scale, const core::Vec3& Growth) noexcept {
    for (i32 Axis = 0; Axis < 3; ++Axis) {
        Scale[Axis] = Scale[Axis] == 0.0f ? Growth[Axis] - 1.0f : Scale[Axis] * Growth[Axis];
    }
    return Scale;
}

// The space the entity's Transform is written in: its parent's, or its socket's on the parent; the world's without one.
core::Mat3 FindParentSpace(const world::World& World, world::EntityId Entity) {
    const auto* const ChildOf = World.TryGet<world::ChildOfComponent>(Entity);
    const world::EntityId Parent = ChildOf != nullptr ? World.Resolve(ChildOf->Parent) : world::EntityId{};
    const auto* const ParentPose = World.TryGet<world::GlobalTransformComponent>(Parent);
    if (ParentPose == nullptr) {
        return core::Mat3{1.0f};
    }
    const core::Mat3 Space = RotationAndScale(ParentPose->Rotation, ParentPose->Scale);
    const auto* const Socket = World.TryGet<world::BoneSocketRuntimeComponent>(Entity);
    return Socket != nullptr && Socket->Found ? Space * RotationAndScale(Socket->Rotation, Socket->Scale) : Space;
}

constexpr std::array<f32, 8> MoveStepsM = {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 5.0f, 10.0f};
constexpr std::array<f32, 6> RotateStepsDeg = {5.0f, 10.0f, 15.0f, 30.0f, 45.0f, 90.0f};
constexpr std::array<f32, 4> ScaleSteps = {0.05f, 0.1f, 0.25f, 0.5f};

}  // namespace

std::optional<ViewportView> EditorSession::ImplState::FindViewportView() const {
    const render::Renderer* const Renderer = Editor.RuntimePtr->TryGetRenderer();
    if (Renderer == nullptr || !ViewportRect.has_value() || ViewportRect->SizePixels.x <= 0.0f ||
        ViewportRect->SizePixels.y <= 0.0f) {
        return std::nullopt;
    }
    ViewportView View{
        .Camera = Renderer->GetRenderCamera(),
        .MinPixels = ViewportRect->MinPixels,
        .SizePixels = ViewportRect->SizePixels,
    };
    // The renderer keeps the last frame's camera; the viewer camera has already moved for this one.
    if (const runtime::ViewerCameraInfo Viewer = Editor.RuntimePtr->GetViewerCameraInfo();
        Viewer.Enabled && Viewer.Placed) {
        View.Camera.WorldOrigin = Viewer.Position;
        View.Camera.Forward = Viewer.Rotation * core::Axis::Forward;
        View.Camera.Up = Viewer.Rotation * core::Axis::Up;
    }
    return View;
}

std::span<const world::EntityId> EditorSession::ImplState::ListMarkedEntities() const {
    return IsSequenceCameraUsed() || GameHasInput() ? std::span<const world::EntityId>{} : Editor.Selection.GetAll();
}

std::optional<GizmoPose> EditorSession::ImplState::FindGizmoPose() const {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    if (Immersive || MenuOpen || Dialog.IsOpen() || Editor.OpenWindow != EditorWindow::None ||
        EntityLinks.IsWaitingForClick() || CurrentPlayState() == EditorPlayState::Playing || IsSequenceCameraUsed() ||
        !World.IsAlive(Editor.Selection.GetActive())) {
        return std::nullopt;
    }
    const auto* const Pose = World.TryGet<world::GlobalTransformComponent>(Editor.Selection.GetActive());
    // The place of a prefab's root comes from each instance, so there is nothing to move.
    if (Pose == nullptr || Editor.Selection.GetActive() == Editor.RuntimePtr->FindOpenPrefabRoot()) {
        return std::nullopt;
    }
    return GizmoPose{.Position = Pose->Position, .Rotation = Pose->Rotation, .Scale = Pose->Scale};
}

void EditorSession::ImplState::UpdateViewportPointer(const platform::InputFrame& Input) {
    const std::optional<core::Vec2> Pointer = Editor.Shell.GetPointer();
    const std::optional<ViewportView> View = FindViewportView();
    const std::optional<GizmoPose> Pose = FindGizmoPose();
    HoveredHandle.reset();
    const bool Pressed = Input.WasKeyPressed(platform::KeyCode::MouseLeft);
    if (Immersive || CurrentPlayState() == EditorPlayState::Playing || (Pressed && !IsPointerOnViewport())) {
        EntityLinks.StopWaiting();
    }
    if (!PointerDown || !Pose.has_value() || Editor.Selection.GetActive() != GizmoStart.Active) {
        EndGizmoDrag();
    }
    if (!Pointer.has_value() || !View.has_value()) {
        return;
    }
    if (Gizmo.GetDraggedHandle().has_value()) {
        const bool Snapping = SnapOn !=
            (Input.IsKeyDown(platform::KeyCode::LeftControl) || Input.IsKeyDown(platform::KeyCode::RightControl));
        if (const std::optional<GizmoPose> Next = Gizmo.DragTo(*View, *Pointer, Snapping ? Snap : GizmoSnap{})) {
            if (std::exchange(GizmoStart.DuplicatesFirst, false)) {
                DuplicateSelected();
                GizmoStart.Active = Editor.Selection.GetActive();
                GizmoStart.Entities = ListDraggedEntities();
            }
            DragSelectedTo(*Next);
        }
        return;
    }
    if (Immersive || CurrentPlayState() == EditorPlayState::Playing || !IsPointerOnViewport() ||
        Input.IsKeyDown(platform::KeyCode::MouseRight) || OrbitPivot.has_value()) {
        return;
    }
    if (Pose.has_value()) {
        HoveredHandle = TransformGizmo::FindHandle(*View, *Pose, Handles, *Pointer);
    }
    if (!Pressed) {
        return;
    }
    if (Pose.has_value() && HoveredHandle.has_value()) {
        BeginGizmoDrag(*View, *Pose, *HoveredHandle, *Pointer);
        GizmoStart.DuplicatesFirst =
            Input.IsKeyDown(platform::KeyCode::LeftAlt) || Input.IsKeyDown(platform::KeyCode::RightAlt);
        return;
    }
    world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Hit = FindEntityAlongRay(*Editor.RuntimePtr, View->RayThrough(*Pointer));
    if (EntityLinks.IsWaitingForClick()) {
        if (Hit.IsValid()) {
            EntityLinks.Link(ChooseClicked(World, Hit, world::EntityId{}));
        }
        return;
    }
    const SelectionChange Change = ReadSelectionChange(Input);
    // Ctrl and Shift pick whole instances until a part of one is picked.
    const world::EntityId Active = Editor.Selection.GetActive();
    const bool PicksParts = Change == SelectionChange::Replace || !World.Has<world::PrefabComponent>(Active);
    const world::EntityId Clicked = ChooseClicked(World, Hit, PicksParts ? Active : world::EntityId{});
    if (Change == SelectionChange::Replace) {
        Editor.Selection.Set(Clicked);
    } else if (Change == SelectionChange::Toggle) {
        Editor.Selection.Toggle(Clicked);
    } else if (Clicked.IsValid()) {
        Editor.Selection.Add(Clicked);
    }
}

std::vector<EditorSession::ImplState::DraggedEntity> EditorSession::ImplState::ListDraggedEntities() const {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    std::vector<DraggedEntity> Entities;
    for (const world::EntityId Entity : Editor.Selection.ListTopmost(World)) {
        const auto* const Local = World.TryGet<world::TransformComponent>(Entity);
        const auto* const Global = World.TryGet<world::GlobalTransformComponent>(Entity);
        if (Local == nullptr || Global == nullptr) {
            continue;
        }
        Entities.push_back(
            DraggedEntity{
                .Entity = Entity,
                .World = {.Position = Global->Position, .Rotation = Global->Rotation, .Scale = Global->Scale},
                .Local = *Local,
                .ParentSpace = FindParentSpace(World, Entity),
                .Sent = {},
            }
        );
    }
    return Entities;
}

void EditorSession::ImplState::BeginGizmoDrag(
    const ViewportView& View,
    const GizmoPose& Pose,
    GizmoHandle Handle,
    core::Vec2 Pointer
) {
    GizmoStart = GizmoDragStart{
        .Active = Editor.Selection.GetActive(),
        .Mode = Handles.Mode,
        .World = Pose,
        .Entities = ListDraggedEntities(),
    };
    std::vector<core::Uuid> Held;
    Held.reserve(GizmoStart.Entities.size());
    for (const DraggedEntity& Dragged : GizmoStart.Entities) {
        Held.push_back(Editor.RuntimePtr->GetWorld().GetUuid(Dragged.Entity));
    }
    Gizmo.BeginDrag(View, Pose, Handles, Handle, Pointer);
    BeginPointerDrag(std::move(Held));
}

void EditorSession::ImplState::EndGizmoDrag() {
    if (Gizmo.GetDraggedHandle().has_value()) {
        Gizmo.EndDrag();
        EndPointerDrag();
    }
}

void EditorSession::ImplState::DragSelectedTo(const GizmoPose& Pose) {
    const GizmoPose& Pivot = GizmoStart.World;
    const core::Quat Turned = glm::normalize(Pose.Rotation * glm::inverse(Pivot.Rotation));
    for (DraggedEntity& Dragged : GizmoStart.Entities) {
        const world::TransformComponent& Start = Dragged.Local;
        core::Json Changed = core::Json::MakeObject();
        core::DVec3 MovedM = Pose.Position.OffsetFrom(Pivot.Position);
        switch (GizmoStart.Mode) {
            case GizmoMode::Move:
                break;
            case GizmoMode::Rotate: {
                // The others turn around the gizmo.
                const core::DVec3 FromPivot = Dragged.World.Position.OffsetFrom(Pivot.Position);
                MovedM = (glm::dquat{Turned} * FromPivot) - FromPivot;
                const core::Quat ParentRotation = Dragged.World.Rotation * glm::inverse(Start.Rotation);
                const core::Quat Rotation =
                    glm::normalize(glm::inverse(ParentRotation) * Turned * Dragged.World.Rotation);
                Changed["rotation"] = ToJsonArray(core::PitchYawRollDegOf(Rotation));
                break;
            }
            case GizmoMode::Scale: {
                // The gizmo only multiplies, so its factor is the same in the parent's space.
                Changed["scale"] = ToJsonArray(Grow(Start.Scale, Pose.Growth));
                // The others move away from the gizmo as they grow, so what is built of them stays together.
                const core::DVec3 FromPivot = Dragged.World.Position.OffsetFrom(Pivot.Position);
                const glm::dquat Axes{Pivot.Rotation};
                MovedM = (Axes * ((glm::inverse(Axes) * FromPivot) * core::DVec3{Pose.Growth})) - FromPivot;
                break;
            }
        }
        if (MovedM != core::DVec3{0.0} || GizmoStart.Mode == GizmoMode::Move) {
            if (glm::determinant(Dragged.ParentSpace) == 0.0f) {
                continue;
            }
            const core::WorldPosition64 Position =
                RoundForSaving(Start.Position.Translated(glm::inverse(glm::dmat3{Dragged.ParentSpace}) * MovedM));
            Changed["position"] = core::Json{Position.X, Position.Y, Position.Z};
        }
        if (Changed == Dragged.Sent) {
            continue;
        }
        Dragged.Sent = Changed;
        Editor.EditComponent(
            Editor.RuntimePtr->GetWorld().GetUuid(Dragged.Entity),
            world::TransformComponent::DescribeType().Name,
            std::move(Changed)
        );
    }
}

void EditorSession::ImplState::DrawGizmo(core::UiDrawList& Out) const {
    const std::optional<ViewportView> View = FindViewportView();
    const std::optional<GizmoPose> Pose = FindGizmoPose();
    if (View.has_value() && Pose.has_value()) {
        const std::optional<GizmoHandle> Dragged = Gizmo.GetDraggedHandle();
        TransformGizmo::Draw(Out, *View, *Pose, Handles, Dragged.has_value() ? Dragged : HoveredHandle);
    }
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListSnapRows() {
    std::vector<ShellMenuRow> Rows;
    const auto AddRows = [&Rows, this](const char* Label, const auto& Steps, f32& Chosen, const auto& Describe) {
        for (const f32 Step : Steps) {
            Rows.push_back(
                ShellMenuRow{
                    .Item =
                        EditorMenuItem{
                            .Label = Label,
                            .Text = Describe(Step),
                            .Checked = Step == Chosen,
                            .GroupStart = Step == Steps.front() && !Rows.empty(),
                        },
                    .Run = [this, Step, &Chosen] {
                        Chosen = Step;
                        SnapOn = true;
                    },
                }
            );
        }
    };
    AddRows("editor.item.snap_move", MoveStepsM, Snap.MoveM, [](f32 Step) {
        return Step < 1.0f ? std::format("{:.0f} cm", Step * 100.0f) : std::format("{:.0f} m", Step);
    });
    AddRows("editor.item.snap_rotate", RotateStepsDeg, Snap.Rotate.Value, [](f32 Step) {
        return std::format("{:.0f}°", Step);
    });
    AddRows("editor.item.snap_scale", ScaleSteps, Snap.Scale, [](f32 Step) {
        return std::format("{:.0f}%", Step * 100.0f);
    });
    return Rows;
}

void EditorSession::ImplState::UpdateGizmoTools(EditorShellResource& State) const {
    State.GizmoMoveOn = Handles.Mode == GizmoMode::Move;
    State.GizmoRotateOn = Handles.Mode == GizmoMode::Rotate;
    State.GizmoScaleOn = Handles.Mode == GizmoMode::Scale;
    State.GizmoMoveKeys = Editor.DescribeKey(ShortcutCommand::GizmoMove);
    State.GizmoRotateKeys = Editor.DescribeKey(ShortcutCommand::GizmoRotate);
    State.GizmoScaleKeys = Editor.DescribeKey(ShortcutCommand::GizmoScale);
    State.GizmoAxesIcon = Handles.LocalAxes ? "editor.icon.axes_local" : "editor.icon.axes_world";
    State.GizmoAxesTip = Handles.LocalAxes ? "editor.tip.axes_local" : "editor.tip.axes_world";
    State.SnapOn = SnapOn;
}

}  // namespace plana::editor
