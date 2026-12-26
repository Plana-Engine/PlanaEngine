#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "EntitySelection.h"
#include "ShapePainter.h"
#include "ViewportPicking.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/EntityBounds.h"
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

// A press that moves less is a click.
constexpr f32 ClickSpreadPixels = 3.0f;
constexpr std::chrono::milliseconds SlowestDoubleClick{500};

void DrawSelectionBox(core::UiDrawList& Out, const ViewportView& View, core::Vec2 From, core::Vec2 To) {
    constexpr u32 EdgeColor = 0xFFFFFFFFu;
    constexpr u32 FillColor = 0x20FFFFFFu;
    const std::array Corners = {From, core::Vec2{To.x, From.y}, To, core::Vec2{From.x, To.y}};
    PaintOnView(Out, View, [&Corners](ShapePainter& Painter) {
        Painter.AddConvex(Corners, FillColor);
        for (usize Index = 0; Index < Corners.size(); ++Index) {
            Painter.AddLine(Corners[Index], Corners[(Index + 1u) % Corners.size()], 1.0f, EdgeColor);
        }
    });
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
    const std::optional<core::Vec2> Pointer = Editor.Shell.TryGetPointer();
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
    LastPress.Held = LastPress.Held && PointerDown;
    if (LastPress.Held) {
        SelectInBox(*View);
        return;
    }
    if (Gizmo.TryGetDraggedHandle().has_value()) {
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
    const std::vector<world::EntityId> Hits = ListEntitiesAlongRay(*Editor.RuntimePtr, View->RayThrough(*Pointer));
    if (EntityLinks.IsWaitingForClick()) {
        if (!Hits.empty()) {
            EntityLinks.Link(ChooseClicked(World, Hits.front(), world::EntityId{}));
        }
        return;
    }
    const SelectionChange Change = ReadSelectionChange(Input);
    const auto Now = std::chrono::steady_clock::now();
    // A double click means one thing, not the one behind it.
    const bool SamePlace = Change == SelectionChange::Replace && Now - LastPress.At > SlowestDoubleClick &&
        glm::distance(LastPress.Pointer, *Pointer) < ClickSpreadPixels;
    const world::EntityId Hit = ChooseAlongRay(Hits, SamePlace);
    const std::span<const world::EntityId> Selected = Editor.Selection.GetAll();
    LastPress = {.Pointer = *Pointer, .At = Now, .Kept = {}, .Held = true};
    if (Change != SelectionChange::Replace) {
        LastPress.Kept.assign(Selected.begin(), Selected.end());
    }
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

// The nearest one; pressed at the same place again, the one behind what is selected there.
world::EntityId EditorSession::ImplState::ChooseAlongRay(std::span<const world::EntityId> Hits, bool SamePlace) const {
    if (Hits.empty()) {
        return {};
    }
    const auto Selected = std::ranges::find(Hits, Editor.Selection.GetActive());
    if (!SamePlace || Selected == Hits.end()) {
        return Hits.front();
    }
    return std::next(Selected) == Hits.end() ? Hits.front() : *std::next(Selected);
}

void EditorSession::ImplState::SelectInBox(const ViewportView& View) {
    const core::Vec2 Pointer = Editor.Shell.TryGetPointer().value_or(LastPress.Pointer);
    LastPress.Moved = LastPress.Moved || glm::distance(Pointer, LastPress.Pointer) >= ClickSpreadPixels;
    if (!LastPress.Moved) {
        return;
    }
    std::vector<world::EntityId> Chosen = LastPress.Kept;
    for (const world::EntityId Entity : ListEntitiesInBox(*Editor.RuntimePtr, View, LastPress.Pointer, Pointer)) {
        if (!std::ranges::contains(Chosen, Entity)) {
            Chosen.push_back(Entity);
        }
    }
    if (!std::ranges::equal(Chosen, Editor.Selection.GetAll())) {
        Editor.Selection.SetRange(std::move(Chosen));
    }
}

void EditorSession::ImplState::ViewAlongAxis(const core::Vec3& Direction) {
    if (!IsViewerCameraUsed()) {
        return;
    }
    const runtime::ViewerCameraInfo View = Editor.RuntimePtr->GetViewerCameraInfo();
    constexpr f32 AheadM = 5.0f;
    Editor.RuntimePtr->ViewAlong(
        Direction,
        FindOrbitPivot().value_or(View.Position.Translated(View.Rotation * core::Axis::Forward * AheadM))
    );
}

void EditorSession::ImplState::ViewFromSelected() {
    const auto* const Pose =
        Editor.RuntimePtr->GetWorld().TryGet<world::GlobalTransformComponent>(Editor.Selection.GetActive());
    if (Pose != nullptr && IsViewerCameraUsed()) {
        Editor.RuntimePtr->PlaceViewerCamera(Pose->Position, Pose->Rotation);
    }
}

namespace {

// The entity's own position, as its file has it, once it moved by OffsetM in the world.
[[nodiscard]] std::optional<core::Json> MovePosition(
    const world::World& World,
    world::EntityId Entity,
    const core::DVec3& OffsetM
) {
    const auto* const Local = World.TryGet<world::TransformComponent>(Entity);
    const core::Mat3 Space = FindParentSpace(World, Entity);
    if (Local == nullptr || glm::determinant(Space) == 0.0f) {
        return std::nullopt;
    }
    const core::WorldPosition64 Moved =
        RoundForSaving(Local->Position.Translated(glm::inverse(glm::dmat3{Space}) * OffsetM));
    return core::Json{Moved.X, Moved.Y, Moved.Z};
}

}  // namespace

void EditorSession::ImplState::SnapSelectedToFloor() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    usize Snapped = 0;
    Editor.RunAsOneStep([&] {
        for (const world::EntityId Entity : Editor.Selection.ListTopmost(World)) {
            const std::vector<world::EntityId> Whole = World.CollectWithDescendants(Entity);
            const std::optional<runtime::EntityBounds> Bounds =
                runtime::MeasureEntityBounds(World, Editor.RuntimePtr->GetAssetManager(), Whole);
            if (!Bounds.has_value()) {
                continue;
            }
            const core::DVec3 Center = Bounds->GetCenter();
            const std::optional<SurfaceHit> Floor = FindSurfaceAlongRay(
                *Editor.RuntimePtr,
                WorldRay{
                    .Origin = core::WorldPosition64(Center.x, Bounds->Max.y, Center.z),
                    .Direction = -core::Axis::Up,
                },
                Whole
            );
            if (!Floor.has_value()) {
                continue;
            }
            const f64 DropM = Bounds->Max.y - static_cast<f64>(Floor->DistanceM) - Bounds->Min.y;
            if (std::optional<core::Json> Position = MovePosition(World, Entity, {0.0, DropM, 0.0})) {
                Editor.EditComponent(
                    World.GetUuid(Entity),
                    world::TransformComponent::DescribeType().Name,
                    {{"position", *std::move(Position)}}
                );
                ++Snapped;
            }
        }
    });
    if (Snapped == 0u) {
        Editor.ShowStatus(Editor.Translate("editor.status.no_floor"));
    }
}

// Shown in the Details rows of the active one alone, so only it moves.
void EditorSession::ImplState::MoveSelectedToView() {
    const runtime::ViewerCameraInfo View = Editor.RuntimePtr->GetViewerCameraInfo();
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Active = Editor.Selection.GetActive();
    const auto* const Local = World.TryGet<world::TransformComponent>(Active);
    const auto* const Global = World.TryGet<world::GlobalTransformComponent>(Active);
    if (Local == nullptr || Global == nullptr || !View.Placed) {
        return;
    }
    std::optional<core::Json> Position = MovePosition(World, Active, View.Position.OffsetFrom(Global->Position));
    if (!Position.has_value()) {
        return;
    }
    const core::Quat ParentRotation = Global->Rotation * glm::inverse(Local->Rotation);
    Editor.EditComponent(
        World.GetUuid(Active),
        world::TransformComponent::DescribeType().Name,
        {{"position", *std::move(Position)},
         {"rotation", ToJsonArray(core::PitchYawRollDegOf(glm::inverse(ParentRotation) * View.Rotation))}}
    );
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
    std::vector<std::string> Held;
    Held.reserve(GizmoStart.Entities.size());
    for (const DraggedEntity& Dragged : GizmoStart.Entities) {
        Held.push_back(Editor.RuntimePtr->GetWorld().GetUuid(Dragged.Entity).ToString());
    }
    Gizmo.BeginDrag(View, Pose, Handles, Handle, Pointer);
    BeginPointerDrag(std::move(Held));
}

void EditorSession::ImplState::EndGizmoDrag() {
    if (Gizmo.TryGetDraggedHandle().has_value()) {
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
        const std::optional<GizmoHandle> Dragged = Gizmo.TryGetDraggedHandle();
        TransformGizmo::Draw(Out, *View, *Pose, Handles, Dragged.has_value() ? Dragged : HoveredHandle);
    }
    if (View.has_value() && LastPress.Held && LastPress.Moved) {
        DrawSelectionBox(Out, *View, LastPress.Pointer, Editor.Shell.TryGetPointer().value_or(LastPress.Pointer));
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
