#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ContentBrowser.h"
#include "EditorSessionState.h"
#include "EntityRows.h"
#include "ViewportView.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Math.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"

namespace plana::editor {

namespace {

enum class CreatePlace : u8 { OnSurface, AtView };

[[nodiscard]] world::EntityId FindEntityWith(const world::World& World, std::string_view Component) {
    const world::IComponentPool* const Pool = World.FindPoolByName(Component);
    const std::span<const world::EntityId> Entities =
        Pool != nullptr ? Pool->GetDenseEntities() : std::span<const world::EntityId>{};
    return Entities.empty() ? world::EntityId{} : Entities.front();
}

// How far a primitive reaches below its origin.
[[nodiscard]] f64 MeasureDepthM(std::string_view Primitive) {
    f32 LowestM = 0.0f;
    for (const asset::BuiltinPrimitiveVertex& Vertex : asset::BuildBuiltinPrimitiveMesh(Primitive).Vertices) {
        LowestM = std::min(LowestM, Vertex.Position.y);
    }
    return static_cast<f64>(-LowestM);
}

[[nodiscard]] f64 SnapTo(f64 Value, f32 Step) noexcept {
    return Step > 0.0f ? std::round(Value / static_cast<f64>(Step)) * static_cast<f64>(Step) : Value;
}

constexpr core::Vec3 Down{-90.0f, 0.0f, 0.0f};
constexpr core::Vec3 Afternoon{-50.0f, 30.0f, 0.0f};

}  // namespace

struct EditorSession::ImplState::CreateKind {
    const char* Icon;
    const char* Label;
    std::string_view Name;
    std::string_view Primitive{};
    std::string_view Component{};
    CreatePlace Place = CreatePlace::OnSurface;
    f64 AboveSurfaceM = 0.0;
    core::Vec3 PitchYawRollDeg{0.0f};
    // The scene uses only one: a second one is not made, or is told apart in the status bar.
    bool UsedOnce = false;
    bool GroupStart = false;
};

// Primitives come with their mesh and collider.
std::span<const EditorSession::ImplState::CreateKind> EditorSession::ImplState::ListCreateKinds() {
    static constexpr std::array<CreateKind, 15> Kinds = {{
        {.Icon = "editor.icon.entity", .Label = "editor.item.empty_entity", .Name = "Entity"},
        {.Icon = "editor.icon.entity_mesh",
         .Label = "editor.item.cube",
         .Name = "Cube",
         .Primitive = asset::BuiltinBoxMeshPath,
         .GroupStart = true},
        {.Icon = "editor.icon.sphere",
         .Label = "editor.item.sphere",
         .Name = "Sphere",
         .Primitive = asset::BuiltinSphereMeshPath},
        {.Icon = "editor.icon.cylinder",
         .Label = "editor.item.cylinder",
         .Name = "Cylinder",
         .Primitive = asset::BuiltinCylinderMeshPath},
        {.Icon = "editor.icon.cone",
         .Label = "editor.item.cone",
         .Name = "Cone",
         .Primitive = asset::BuiltinConeMeshPath},
        {.Icon = "editor.icon.capsule",
         .Label = "editor.item.capsule",
         .Name = "Capsule",
         .Primitive = asset::BuiltinCapsuleMeshPath},
        {.Icon = "editor.icon.plane",
         .Label = "editor.item.plane",
         .Name = "Plane",
         .Primitive = asset::BuiltinPlaneMeshPath},
        {.Icon = "editor.icon.ramp",
         .Label = "editor.item.ramp",
         .Name = "Ramp",
         .Primitive = asset::BuiltinRampMeshPath},
        {.Icon = "editor.icon.entity_light",
         .Label = "editor.item.point_light",
         .Name = "Point Light",
         .Component = "PointLight",
         .AboveSurfaceM = 2.0,
         .GroupStart = true},
        {.Icon = "editor.icon.spot_light",
         .Label = "editor.item.spot_light",
         .Name = "Spot Light",
         .Component = "SpotLight",
         .AboveSurfaceM = 2.0,
         .PitchYawRollDeg = Down},
        {.Icon = "editor.icon.entity_light",
         .Label = "editor.item.rect_light",
         .Name = "Rect Light",
         .Component = "RectLight",
         .AboveSurfaceM = 2.0,
         .PitchYawRollDeg = Down},
        {.Icon = "editor.icon.entity_sun",
         .Label = "editor.item.directional_light",
         .Name = "Directional Light",
         .Component = "DirectionalLight",
         .AboveSurfaceM = 2.0,
         .PitchYawRollDeg = Afternoon,
         .UsedOnce = true},
        {.Icon = "editor.icon.entity_camera",
         .Label = "editor.item.camera",
         .Name = "Camera",
         .Component = "Camera",
         .Place = CreatePlace::AtView,
         .UsedOnce = true,
         .GroupStart = true},
        {.Icon = "editor.icon.entity_player_start",
         .Label = "editor.item.player_start",
         .Name = "Player Start",
         .Component = "PlayerStart"},
        {.Icon = "editor.icon.entity_environment",
         .Label = "editor.item.environment",
         .Name = "Environment",
         .Component = "Environment",
         .UsedOnce = true},
    }};
    return Kinds;
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListCreateRows() {
    std::vector<ShellMenuRow> Rows;
    for (const CreateKind& Kind : ListCreateKinds()) {
        Rows.push_back(
            ShellMenuRow{
                .Item =
                    EditorMenuItem{
                        .Icon = Kind.Icon,
                        .Label = Kind.Label,
                        .Disabled = Effect.IsOpen(),
                        .GroupStart = Kind.GroupStart,
                    },
                .Run = [this, &Kind] {
                    CreateEntity(Kind);
                },
            }
        );
    }
    Rows.push_back(NewParticleEffectRow());
    return Rows;
}

ShellMenuRow EditorSession::ImplState::NewParticleEffectRow() {
    return ShellMenuRow{
        .Item = EditorMenuItem{.Label = "editor.item.new_effect", .GroupStart = true},
        .Run = [this] {
            OpenDialog(EditorDialog::NewParticleEffect);
        },
    };
}

std::optional<core::WorldPosition64> EditorSession::ImplState::FindPlace(f32 NdcX, f32 NdcY) const {
    std::optional<core::WorldPosition64> Place = FindViewportPoint(*Editor.RuntimePtr, NdcX, NdcY);
    if (Place.has_value() && SnapOn) {
        Place->X = SnapTo(Place->X, Snap.MoveM);
        Place->Z = SnapTo(Place->Z, Snap.MoveM);
    }
    return Place;
}

void EditorSession::ImplState::CreateEntity(const CreateKind& Kind) {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Used = !Kind.UsedOnce ? world::EntityId{}
        : Kind.Place == CreatePlace::AtView     ? world::SelectActiveCamera(World).Entity
                                                : FindEntityWith(World, Kind.Component);
    if (Used.IsValid() && Kind.Component == world::EnvironmentComponent::DescribeType().Name) {
        Editor.Selection.Set(Used);
        Editor.ShowStatus(Editor.Translate("editor.status.has_one", {{"name", EntityLabel(World, Used)}}));
        return;
    }

    core::WorldPosition64 Position = FindPlace(0.0f, 0.0f).value_or(core::WorldPosition64{0.0, 0.0, 0.0});
    core::Vec3 PitchYawRollDeg = Kind.PitchYawRollDeg;
    if (const runtime::ViewerCameraInfo View = Editor.RuntimePtr->GetViewerCameraInfo();
        Kind.Place == CreatePlace::AtView && View.Placed) {
        Position = RoundForSaving(View.Position);
        PitchYawRollDeg = core::PitchYawRollDegOf(View.Rotation);
    } else {
        Position.Y = RoundForSaving(
            Position.Y + Kind.AboveSurfaceM + (Kind.Primitive.empty() ? 0.0 : MeasureDepthM(Kind.Primitive))
        );
    }
    core::Json Components{
        {"Transform",
         {{"position", {Position.X, Position.Y, Position.Z}},
          {"rotation",
           {RoundForSaving(PitchYawRollDeg.x), RoundForSaving(PitchYawRollDeg.y), RoundForSaving(PitchYawRollDeg.z)}}}},
    };
    if (!Kind.Component.empty()) {
        Components[Kind.Component] = core::Json::MakeObject();
    }
    if (Used.IsValid() && Kind.Place == CreatePlace::AtView) {
        Components[Kind.Component]["is_active"] = false;
    }
    const std::string Name = World.MakeUniqueName(Kind.Name);
    core::Json Params{{"name", Name}, {"components", std::move(Components)}};
    if (!Kind.Primitive.empty()) {
        Params["primitive"] = Kind.Primitive;
    }
    const std::string UsedName = Used.IsValid() ? EntityLabel(World, Used) : std::string();
    const core::Result<core::Json> Spawned = Editor.InvokeAsPerson("entity_spawn", Params);
    if (!Spawned) {
        return;
    }
    Editor.Selection.Set(World.FindEntityByUuid(core::Uuid::Parse(Spawned->StringOr("uuid")).value_or(core::Uuid{})));
    Editor.ShowStatus(Editor.Translate("editor.status.created", {{"name", Name}}));
    if (Used.IsValid()) {
        const bool IsCamera = Kind.Place == CreatePlace::AtView;
        Editor.AddStatus(
            "; " +
            Editor.Translate(
                IsCamera ? "editor.status.other_camera_used" : "editor.status.other_sun_used",
                {{"name", UsedName}}
            )
        );
    }
}

}  // namespace plana::editor
