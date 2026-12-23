#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "InputRows.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputPrompt.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/Particles.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Sound.h"
#include "plana/world/TuningFile.h"

namespace plana::editor {

namespace {

// The engine's tunings in the order Project Settings lists them; the game's own come after them.
struct EngineTuning {
    std::string_view Category;
    std::string_view Name;
};
constexpr std::array<EngineTuning, 8> EngineTunings = {{
    {.Category = "Rendering", .Name = render_extract::RenderTuningParams::TuningName},
    {.Category = "Input", .Name = platform::InputBindingsParams::TuningName},
    {.Category = "Input", .Name = platform::InputPromptParams::TuningName},
    {.Category = "Physics", .Name = physics::PhysicsLayersTuningParams::TuningName},
    {.Category = "Physics", .Name = physics::SurfaceMaterialsTuningParams::TuningName},
    {.Category = "Animation", .Name = anim::AnimationTuningParams::TuningName},
    {.Category = "Animation", .Name = anim::SpringBoneTuningParams::TuningName},
    {.Category = "Debug", .Name = world::DebugDrawParams::TuningName},
}};

// Adds the material paths Mesh draws with: a cooked mesh's slots, or every mesh's slots of a cooked model. None while a
// mesh is still loading.
void AddMeshMaterials(asset::AssetManager& Assets, std::string_view Mesh, std::vector<std::string>& Out) {
    if (const asset::CookedModelEntry* Model = Assets.FindModelPrefab(Mesh); Model != nullptr) {
        for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
            if (!Node.MeshLogicalPath.empty()) {
                AddMeshMaterials(Assets, Node.MeshLogicalPath, Out);
            }
        }
        return;
    }
    const asset::MeshLease Lease = Assets.LoadMeshAsync(Mesh);
    if (!Lease.HoldsSlot() || Assets.GetState(Lease.Get()) != asset::AssetLoadState::Ready) {
        return;
    }
    if (const asset::MeshAssetPtr Data = Assets.GetMesh(Lease.Get()); Data != nullptr) {
        for (const std::string& Path : Data->MaterialSlotPaths) {
            if (!Path.empty() && !std::ranges::contains(Out, Path)) {
                Out.push_back(Path);
            }
        }
    }
}

constexpr std::string_view UnsavedMark = " *";

std::string_view FileName(std::string_view Path) {
    return Path.substr(Path.find_last_of('/') + 1u);
}

// What a person calls the entity: its name, or its index while it has none.
std::string EntityLabel(const world::World& WorldRef, world::EntityId Entity) {
    const auto* Name = WorldRef.TryGet<world::NameComponent>(Entity);
    return Name != nullptr && !Name->Name.empty() ? Name->Name : std::format("Entity #{}", Entity.Index);
}

// False for a component that only holds what the engine or the game computes while it runs; agents read those values
// with entity_inspect.
bool IsEditedByPeople(const world::IComponentPool& Pool) {
    const std::vector<core::FieldDescriptor>& Fields = Pool.GetTypeDescriptor().Fields;
    return !Pool.HasWriteOwner() && (Fields.empty() || std::ranges::any_of(Fields, IsShownField));
}

// The cooked materials the entity and the entities under it draw with, in the order found.
std::vector<std::string> ListEntityMaterials(
    asset::AssetManager& Assets,
    const world::World& WorldRef,
    world::EntityId Selected
) {
    std::vector<std::string> Out;
    if (!WorldRef.IsAlive(Selected)) {
        return Out;
    }
    WorldRef.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent& Mesh) {
        if (!IsUnder(WorldRef, Entity, Selected)) {
            return;
        }
        const auto* Override = WorldRef.TryGet<world::MaterialOverrideComponent>(Entity);
        if (Override != nullptr && Override->MaterialAssetPath.IsSet()) {
            const std::string& Path = Override->MaterialAssetPath.GetPath();
            if (!std::ranges::contains(Out, Path)) {
                Out.push_back(Path);
            }
            return;
        }
        if (Mesh.MeshAssetPath.IsSet()) {
            AddMeshMaterials(Assets, Mesh.MeshAssetPath.GetPath(), Out);
        }
    });
    return Out;
}

// The light the scene's sun comes from: the first visible DirectionalLight, or the first one while all are hidden.
world::EntityId FindSun(const world::World& WorldRef) {
    world::EntityId First{};
    world::EntityId Shown{};
    WorldRef.Each<world::DirectionalLightComponent, world::GlobalVisibilityComponent>(
        [&](world::EntityId Entity,
            const world::DirectionalLightComponent&,
            const world::GlobalVisibilityComponent& Visibility) {
            if (!First.IsValid()) {
                First = Entity;
            }
            if (Visibility.Visible && !Shown.IsValid()) {
                Shown = Entity;
            }
        }
    );
    return Shown.IsValid() ? Shown : First;
}

// What the Outliner lists: the entities attached to nothing, and under each entity's index the ones attached to it.
struct EntityTree {
    std::vector<world::EntityId> Roots;
    std::unordered_map<u32, std::vector<world::EntityId>> Children;
    usize MatchCount = 0;
};

// The entities whose names match Search, with the ones they are attached to, so a match is found where it belongs.
EntityTree BuildEntityTree(
    const world::World& WorldRef,
    std::span<const world::EntityId> Entities,
    std::string_view Search
) {
    EntityTree Tree;
    std::unordered_set<u32> Listed;
    for (const world::EntityId Entity : Entities) {
        if (!MatchesSearch(EntityLabel(WorldRef, Entity), Search)) {
            continue;
        }
        ++Tree.MatchCount;
        for (world::EntityId Above = Entity; WorldRef.IsAlive(Above) && Listed.insert(Above.Index).second;) {
            Above = ParentOf(WorldRef, Above);
        }
    }
    for (const world::EntityId Entity : Entities) {
        if (Listed.contains(Entity.Index)) {
            const world::EntityId Parent = ParentOf(WorldRef, Entity);
            (WorldRef.IsAlive(Parent) ? Tree.Children[Parent.Index] : Tree.Roots).push_back(Entity);
        }
    }
    return Tree;
}

// The string key of the icon for what the entity mainly is.
std::string_view PickKindIcon(const world::World& WorldRef, world::EntityId Entity, bool HasChildren) {
    if (WorldRef.Has<world::CameraComponent>(Entity)) {
        return "editor.icon.entity_camera";
    }
    if (WorldRef.Has<world::DirectionalLightComponent>(Entity)) {
        return "editor.icon.entity_sun";
    }
    if (WorldRef.Has<world::PointLightComponent>(Entity) || WorldRef.Has<world::SpotLightComponent>(Entity)) {
        return "editor.icon.entity_light";
    }
    if (WorldRef.Has<gameplay::PlayerStartComponent>(Entity)) {
        return "editor.icon.entity_player_start";
    }
    if (WorldRef.Has<anim::SkinnedMeshComponent>(Entity) ||
        WorldRef.Has<physics::CharacterControllerComponent>(Entity)) {
        return "editor.icon.entity_character";
    }
    if (WorldRef.Has<world::ParticleEffectComponent>(Entity)) {
        return "editor.icon.entity_particles";
    }
    if (WorldRef.Has<world::AmbientSoundComponent>(Entity)) {
        return "editor.icon.entity_sound";
    }
    if (WorldRef.Has<world::EnvironmentComponent>(Entity)) {
        return "editor.icon.entity_environment";
    }
    if (WorldRef.Has<world::MeshComponent>(Entity)) {
        return "editor.icon.entity_mesh";
    }
    return HasChildren ? "editor.icon.entity_group" : "editor.icon.entity";
}

// The entity's components as Details lists them: where it is first, then by name.
std::vector<const world::IComponentPool*> ListDetailsPools(const world::World& WorldRef, world::EntityId Entity) {
    std::vector<const world::IComponentPool*> Pools = WorldRef.GetEntityComponentPools(Entity);
    std::ranges::stable_partition(Pools, [](const world::IComponentPool* Pool) {
        return Pool->GetTypeDescriptor().Name == world::TransformComponent::DescribeType().Name;
    });
    return Pools;
}

}  // namespace

void EditorSession::ImplState::EditComponent(
    const core::Uuid& Entity,
    const std::string& ComponentName,
    core::Json Changed
) {
    core::Json Params{{"uuid", Entity.ToString()}};
    if (ComponentName == world::NameComponent::DescribeType().Name) {
        Params["set_name"] = std::move(Changed["name"]);
    } else {
        Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
    }
    RunAsPerson("entity_patch", Params);
}

void EditorSession::ImplState::UpdateHierarchyRows() {
    world::World& WorldRef = RuntimePtr->GetWorld();
    std::vector<world::EntityId> Entities = WorldRef.GetAliveEntitiesSorted();
    if (const world::EntityId Root = RuntimePtr->FindOpenPrefabRoot(); Root.IsValid()) {
        if (!InitialSelectionDone) {
            OpenEntities.insert(WorldRef.GetUuid(Root));
        }
        std::erase_if(Entities, [&WorldRef](world::EntityId Entity) {
            return WorldRef.IsSpawnedAtRuntime(Entity);
        });
    }
    if (!InitialSelectionDone && !WorldRef.IsAlive(Selection.GetActive()) && !Entities.empty()) {
        Selection.Set(Entities.front());
        InitialSelectionDone = true;
    }
    OpenAncestorsOfNewSelection();
    const EntityTree Tree = BuildEntityTree(WorldRef, Entities, OutlinerSearch);
    EditorShellResource& State = Shell.GetResource();
    auto& Rows = State.Entities;
    usize Shown = 0;
    const world::SceneEditSet& Edits = RuntimePtr->GetSceneEdits();
    // Depth first: an entity's children come right after it.
    std::vector<std::pair<world::EntityId, u32>> Pending;
    const auto PushAll = [&Pending](const std::vector<world::EntityId>& Listed, u32 Depth) {
        for (const world::EntityId Entity : std::views::reverse(Listed)) {
            Pending.emplace_back(Entity, Depth);
        }
    };
    PushAll(Tree.Roots, 0u);
    while (!Pending.empty()) {
        const auto [Entity, Depth] = Pending.back();
        Pending.pop_back();
        const auto Children = Tree.Children.find(Entity.Index);
        const bool HasChildren = Children != Tree.Children.end();
        const bool Open = HasChildren && (!OutlinerSearch.empty() || OpenEntities.contains(WorldRef.GetUuid(Entity)));
        if (Open) {
            PushAll(Children->second, Depth + 1u);
        }
        if (Shown == Rows.size()) {
            Rows.emplace_back();
        }
        EditorEntityItem& Row = Rows[Shown++];
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Entity);
        const std::string_view Name = EntityName != nullptr ? std::string_view(EntityName->Name) : std::string_view{};
        if (Row.Target.Entity != Entity || Row.Name != Name) {
            Row.Target = WorldRef.MakeRef(Entity);
            Row.Name = Name;
        }
        Row.Text = EntityLabel(WorldRef, Entity);
        if (!Edits.IsEmpty() && Edits.FindEntityEdits(WorldRef.GetUuid(Entity)) != nullptr) {
            Row.Text += UnsavedMark;
        }
        Row.Style = Selection.Contains(Entity) ? "editor_selected" : "row";
        constexpr u32 IndentPixels = 14;
        Row.Indent = std::format("{}px", Depth * IndentPixels);
        Row.HasChildren = HasChildren;
        Row.Arrow = Open ? "editor.icon.open" : "editor.icon.closed";
        Row.KindIcon = PickKindIcon(WorldRef, Entity, HasChildren);
        const auto* Visibility = WorldRef.TryGet<world::VisibilityComponent>(Entity);
        const bool Hidden = Visibility != nullptr && Visibility->Value == world::Visibility::Hidden;
        Row.VisibilityIcon = Hidden ? "editor.icon.eye_off" : "editor.icon.eye";
    }
    Rows.resize(Shown);
    ScrollToNewSelection();
    const std::string& ScenePath = RuntimePtr->GetLoadedScenePath();
    const std::string Scene = std::format(
        "{}{}",
        ScenePath.empty() ? std::string_view("No scene") : FileName(ScenePath),
        Edits.IsEmpty() ? std::string_view{} : UnsavedMark
    );
    State.OutlinerCount = OutlinerSearch.empty()
        ? std::format("{}  ·  {} entities", Scene, Entities.size())
        : std::format("{}  ·  {} of {} entities", Scene, Tree.MatchCount, Entities.size());
}

void EditorSession::ImplState::OpenAncestorsOfNewSelection() {
    const world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId Active = Selection.GetActive();
    if (Active == RevealedEntity || !WorldRef.IsAlive(Active)) {
        return;
    }
    for (world::EntityId Above = ParentOf(WorldRef, Active); WorldRef.IsAlive(Above);
         Above = ParentOf(WorldRef, Above)) {
        OpenEntities.insert(WorldRef.GetUuid(Above));
    }
}

void EditorSession::ImplState::ScrollToNewSelection() {
    const world::EntityId Active = Selection.GetActive();
    if (Active == RevealedEntity) {
        return;
    }
    RevealedEntity = Active;
    Shell.ScrollToStart("inspector_rows");
    const auto& Rows = Shell.GetResource().Entities;
    const auto Row = std::ranges::find_if(Rows, [Active](const EditorEntityItem& Item) {
        return Item.Target.Entity == Active;
    });
    if (Row != Rows.end()) {
        // The row file's height (engine://editor/ui/entity_row.ui.json).
        constexpr f32 RowPixels = 22.0f;
        const f32 Top = static_cast<f32>(Row - Rows.begin()) * RowPixels;
        Shell.ScrollIntoView("outliner_rows", Top, Top + RowPixels);
    }
}

void EditorSession::ImplState::ToggleChildren(const ui::UiRequestedAction& Action) {
    const std::vector<EditorEntityItem>& Rows = Shell.GetResource().Entities;
    // A search lists every match, so there is nothing to close until it is cleared.
    if (!OutlinerSearch.empty() || !Action.Item.has_value() || *Action.Item >= Rows.size()) {
        return;
    }
    const world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Rows[*Action.Item].Target);
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    if (const core::Uuid Id = WorldRef.GetUuid(Entity); OpenEntities.erase(Id) == 0u) {
        OpenEntities.insert(Id);
    }
}

void EditorSession::ImplState::SelectOutlinerRow(usize Row, world::EntityId Picked) {
    const SelectionChange Change = ReadSelectionChange(FrameKeys);
    if (Change == SelectionChange::Toggle) {
        Selection.Toggle(Picked);
        return;
    }
    const world::EntityId Active = Selection.GetActive();
    if (Change == SelectionChange::Replace) {
        const bool OnlyOne = Selection.GetAll().size() == 1u;
        Selection.Set(OnlyOne && Picked == Active ? world::EntityId{} : Picked);
        return;
    }
    const auto& Rows = Shell.GetResource().Entities;
    const auto From = std::ranges::find_if(Rows, [Active](const EditorEntityItem& Item) {
        return Item.Target.Entity == Active;
    });
    const usize Anchor = From != Rows.end() ? static_cast<usize>(From - Rows.begin()) : Row;
    for (usize Index = std::min(Anchor, Row); Index <= std::max(Anchor, Row); ++Index) {
        Selection.Add(RuntimePtr->GetWorld().Resolve(Rows[Index].Target));
    }
    Selection.Add(Picked);
}

void EditorSession::ImplState::UpdateInspectorRows() {
    EditorShellResource& State = Shell.GetResource();
    InspectorRows = FieldRows{};
    world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId SelectedEntity = Selection.GetActive();
    State.InspectorCanAdd = WorldRef.IsAlive(SelectedEntity);
    State.InspectorCanOpenPrefab = false;
    if (!WorldRef.IsAlive(SelectedEntity)) {
        State.InspectorTitle = "Nothing selected";
        State.InspectorNote = "Select an entity in the Outliner or the viewport to see its components.";
        State.InspectorRows.clear();
        return;
    }
    State.InspectorTitle = Selection.GetAll().size() > 1u
        ? std::format("{}  ·  1 of {} selected", EntityLabel(WorldRef, SelectedEntity), Selection.GetAll().size())
        : EntityLabel(WorldRef, SelectedEntity);
    if (std::as_const(*RuntimePtr).GetSceneEdits().FindEntityEdits(WorldRef.GetUuid(SelectedEntity)) != nullptr) {
        State.InspectorTitle += UnsavedMark;
    }
    State.InspectorNote.clear();
    if (SelectedEntity == RuntimePtr->FindOpenPrefabRoot()) {
        State.InspectorNote = "Prefab root  ·  its place comes from each instance";
    }
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, SelectedEntity)) {
        State.InspectorCanOpenPrefab = true;
        const std::string_view Prefab = FileName(Instance->Prefab.GetPath());
        State.InspectorNote = Instance->LiveInstanceCount > 1u
            ? std::format("{}  ·  edits change all {} instances", Prefab, Instance->LiveInstanceCount)
            : std::string(Prefab);
    }
    for (const world::IComponentPool* Pool : ListDetailsPools(WorldRef, SelectedEntity)) {
        const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
        if (!IsEditedByPeople(*Pool)) {
            continue;
        }
        const usize First = InspectorRows.Items.size();
        InspectorRows.AddSection(
            FieldSection{
                .Section = Component.Name,
                .Label = SpaceWords(Component.Name),
                .OwnerKind = FieldOwnerKind::Component,
                .Owner = Component.Name,
                .Entity = WorldRef.GetUuid(SelectedEntity),
                .Removable = true,
            },
            Component,
            Pool->GetRaw(SelectedEntity),
            Sections
        );
        MarkUnsavedFields(InspectorRows, First);
    }
    AddMaterialRows();
    InspectorRows.KeepMatching(DetailsSearch);
    DrawValuePreviews("details", InspectorRows, Shell);
    State.InspectorRows = std::move(InspectorRows.Items);
}

void EditorSession::ImplState::MarkUnsavedFields(FieldRows& Rows, usize First) const {
    const world::SceneEditSet& SceneEdits = std::as_const(*RuntimePtr).GetSceneEdits();
    for (usize Index = First; Index < Rows.Items.size(); ++Index) {
        const FieldRowSource& Source = Rows.Sources[Index];
        if (Source.Kind != FieldRowKind::Field || !Source.Entity.has_value()) {
            continue;
        }
        const world::SceneEditSet::EntityEdits* const Edits = SceneEdits.FindEntityEdits(*Source.Entity);
        // Every field of a new entity is unsaved, which its title says once.
        if (Edits == nullptr || Edits->Spawned) {
            continue;
        }
        const bool IsName = Source.Owner == world::NameComponent::DescribeType().Name;
        const auto Changed = Edits->ChangedFields.find(Source.Owner);
        const bool Unsaved = IsName
            ? Edits->Header.Contains("name")
            : Changed != Edits->ChangedFields.end() && Changed->second.Contains(Source.Field->JsonKey);
        if (!Unsaved) {
            continue;
        }
        const agent::EditSource* const Editor = Commands->GetUndoStack().FindLastEditor(
            *RuntimePtr,
            *Source.Entity,
            IsName ? std::string_view{} : std::string_view(Source.Owner),
            Source.Field->JsonKey
        );
        const bool ByAgent = Editor != nullptr && Editor->GetKind() == agent::EditSource::Kind::Agent;
        EditorFieldItem& Item = Rows.Items[Index];
        Item.Label += ByAgent ? " * AI" : UnsavedMark;
        Item.LabelStyle = "editor_question";
        Item.Tip += ByAgent ? " (changed by the AI, not saved)" : " (not saved)";
    }
}

std::vector<EditorSession::ImplState::DialogChoice> EditorSession::ImplState::ListAddableComponents() {
    const world::World& World = RuntimePtr->GetWorld();
    const world::EntityId Entity = Selection.GetActive();
    if (!World.IsAlive(Entity)) {
        return {};
    }
    const std::vector<const world::IComponentPool*> Present = World.GetEntityComponentPools(Entity);
    const core::Uuid Id = World.GetUuid(Entity);
    std::vector<DialogChoice> Choices;
    for (const core::TypeDescriptor* const Component : World.GetRegisteredComponents()) {
        const world::IComponentPool* const Pool = World.FindPoolByName(Component->Name);
        if (Pool == nullptr || std::ranges::contains(Present, Pool) || !IsEditedByPeople(*Pool)) {
            continue;
        }
        Choices.push_back(
            DialogChoice{
                .Label = Component->Name,
                .Detail = Component->Description,
                .Run = [this, Id, Name = Component->Name] {
                    EditComponent(Id, Name, core::Json::MakeObject());
                },
            }
        );
    }
    std::ranges::sort(Choices, {}, &DialogChoice::Label);
    return Choices;
}

void EditorSession::ImplState::UpdateEnvironmentRows() {
    if (Shell.GetSelectedTab("details") != "environment"_id) {
        return;
    }
    EnvironmentRows = FieldRows{};
    AddLookRows();
    EnvironmentRows.KeepMatching(DetailsSearch);
    DrawValuePreviews("environment", EnvironmentRows, Shell);
    Shell.GetResource().EnvironmentRows = std::move(EnvironmentRows.Items);
}

void EditorSession::ImplState::AddLookRows() {
    struct LookSection {
        std::string_view Label;
        world::EntityId Entity;
        std::string_view Component;
    };
    const world::World& WorldRef = RuntimePtr->GetWorld();
    // The entities the renderer takes the scene's look from.
    const world::EntityId Sun = FindSun(WorldRef);
    const world::EntityId Sky = WorldRef.Find<world::EnvironmentComponent>();
    const world::EntityId Camera = world::ActiveCameraOf(WorldRef);
    const std::array<LookSection, 3> Light{{
        {"Sun", Sun, world::DirectionalLightComponent::DescribeType().Name},
        {"Sky", Sky, world::EnvironmentComponent::DescribeType().Name},
        {"Fog", Sky, render_extract::FogComponent::DescribeType().Name},
    }};
    const std::array<LookSection, 3> PostProcess{{
        {"Exposure", Camera, world::ExposureComponent::DescribeType().Name},
        {"Effects", Camera, render_extract::PostProcessComponent::DescribeType().Name},
        {"Toon Shading", Sky, render_extract::ToonComponent::DescribeType().Name},
    }};
    const bool OnPreviewStage = RuntimePtr->IsPreviewStageShown();
    const auto FindPool = [&](const LookSection& Look) -> const world::IComponentPool* {
        if (!WorldRef.IsAlive(Look.Entity)) {
            return nullptr;
        }
        for (const world::IComponentPool* Pool : WorldRef.GetEntityComponentPools(Look.Entity)) {
            if (Pool->GetTypeDescriptor().Name == Look.Component) {
                return Pool;
            }
        }
        return nullptr;
    };
    const auto AddCategory = [&](std::string_view Category, std::span<const LookSection> Looks) {
        const bool Empty = std::ranges::none_of(Looks, [&](const LookSection& Look) {
            return FindPool(Look) != nullptr;
        });
        if (Empty || !EnvironmentRows.AddCategory(Category, Category, Sections)) {
            return;
        }
        for (const LookSection& Look : Looks) {
            if (!WorldRef.IsAlive(Look.Entity)) {
                continue;
            }
            const bool OnlyPreview = OnPreviewStage && WorldRef.IsSpawnedAtRuntime(Look.Entity);
            const world::IComponentPool* const Pool = FindPool(Look);
            if (Pool == nullptr) {
                if (!OnlyPreview) {
                    EnvironmentRows.AddButton(
                        FieldOwnerKind::Component,
                        Look.Component,
                        FieldButton::Add,
                        std::format("+ Add {}", Look.Label)
                    );
                    EnvironmentRows.Sources.back().Entity = WorldRef.GetUuid(Look.Entity);
                }
                continue;
            }
            const usize First = EnvironmentRows.Items.size();
            EnvironmentRows.AddSection(
                FieldSection{
                    .Section = std::format("{}/{}", Category, Look.Component),
                    .Label = std::string(Look.Label),
                    .OwnerKind = FieldOwnerKind::Component,
                    .Owner = std::string(Look.Component),
                    .Entity = WorldRef.GetUuid(Look.Entity),
                },
                Pool->GetTypeDescriptor(),
                Pool->GetRaw(Look.Entity),
                Sections
            );
            EnvironmentRows.Items[First].Note =
                OnlyPreview ? "preview only, not saved" : EntityLabel(WorldRef, Look.Entity);
            MarkUnsavedFields(EnvironmentRows, First);
        }
    };
    AddCategory("Env. Light", Light);
    AddCategory("Post Process", PostProcess);
}

void EditorSession::ImplState::UpdateProjectSettingsWindow() {
    EditorShellResource& State = Shell.GetResource();
    State.ProjectSettingsShown = OpenWindow == EditorWindow::ProjectSettings;
    if (!State.ProjectSettingsShown) {
        return;
    }
    const world::World& World = RuntimePtr->GetWorld();
    const auto Slots = World.GetTunings();
    const auto Revisions =
        Slots | std::views::transform([this](const world::TuningSlot& Slot) -> std::optional<u64> {
            return ProjectSections.IsSectionOpen(Slot.Name) ? std::optional{Slot.Revision} : std::nullopt;
        });
    if (std::ranges::equal(ShownTuningRevisions, Revisions)) {
        return;
    }
    ShownTuningRevisions.assign(Revisions.begin(), Revisions.end());
    ProjectSettingsRows = FieldRows{};
    const bool EveryCategory = !ProjectSearch.empty() && SearchesEveryCategory;
    State.ProjectCategories.clear();
    const auto AddTuning = [&](std::string_view Category, const world::TuningSlot& Slot) {
        const std::string Name(Slot.Name);
        const bool Picked = !EveryCategory && Category == ProjectCategory;
        if (State.ProjectCategories.empty() || State.ProjectCategories.back().Label != Category) {
            State.ProjectCategories.push_back(
                EditorReportItem{.Label = std::string(Category), .Style = Picked ? "editor_selected" : "row"}
            );
        }
        if (!Picked && !EveryCategory) {
            return;
        }
        const std::string Label = EveryCategory ? std::format("{}: {}", Category, Name) : Name;
        if (Name == platform::InputBindingsParams::TuningName) {
            if (ProjectSettingsRows.AddHeader(Name, Label, ProjectSections)) {
                const auto& Bindings = World.GetTuning<platform::InputBindingsParams>();
                AddInputBindingRows(ProjectSettingsRows, Bindings, ProjectSections, AddingKeyTo);
            }
        } else if (Name == platform::InputPromptParams::TuningName) {
            if (ProjectSettingsRows.AddHeader(Name, Label, ProjectSections)) {
                AddInputPromptRows(
                    ProjectSettingsRows,
                    World.GetTuning<platform::InputPromptParams>(),
                    ProjectSections
                );
            }
        } else {
            const FieldSection Section{.Section = Name, .Label = Label, .Owner = Name};
            ProjectSettingsRows.AddSection(Section, *Slot.Descriptor, Slot.Find(World), ProjectSections);
        }
        if (ProjectSections.IsSectionOpen(Name)) {
            ProjectSettingsRows.AddButton(
                FieldOwnerKind::Tuning,
                Slot.Name,
                FieldButton::Save,
                std::format("Save {}", world::TuningConfigPath(Slot))
            );
        }
    };
    for (const EngineTuning& Engine : EngineTunings) {
        if (const world::TuningSlot* const Slot = World.FindTuning(Engine.Name); Slot != nullptr) {
            AddTuning(Engine.Category, *Slot);
        }
    }
    for (const world::TuningSlot& Slot : Slots) {
        if (!std::ranges::contains(EngineTunings, Slot.Name, &EngineTuning::Name)) {
            AddTuning("Game", Slot);
        }
    }
    ProjectSettingsRows.KeepMatching(ProjectSearch);
    DrawValuePreviews("project_settings", ProjectSettingsRows, Shell);
    State.ProjectSettingsRows = ProjectSettingsRows.Items;
}

void EditorSession::ImplState::RunProjectSettingsAction(const ui::UiRequestedAction& Action) {
    const std::vector<EditorReportItem>& Categories = Shell.GetResource().ProjectCategories;
    if (Action.Action == "editor.project_search"_id) {
        SearchesEveryCategory = true;
        ProjectSearch = Action.Text;
        ProjectSections.ShowAll = !ProjectSearch.empty();
    } else if (
        Action.Action == "editor.project_category"_id && Action.Item.has_value() && *Action.Item < Categories.size()
    ) {
        SearchesEveryCategory = false;
        ProjectCategory = Categories[*Action.Item].Label;
    } else {
        return;
    }
    AddingKeyTo.reset();
    ShownTuningRevisions.clear();
    Shell.ScrollIntoView("project_settings_rows", 0.0f, 0.0f);
}

void EditorSession::ImplState::SaveTuning(std::string_view Name) {
    if (const core::Result<core::Json> Saved = InvokeAsPerson("tuning_save", {{"domain", std::string(Name)}})) {
        DirtyTuningDomains.erase(std::string(Name));
        StatusBanner = std::format("Saved {}", Saved->StringOr("path"));
    }
}

void EditorSession::ImplState::EditTuning(
    const std::string& Name,
    const std::vector<std::string>& Path,
    core::Json Value
) {
    const core::Json Live = RuntimePtr->GetWorld().TuningToJson(Name, core::FieldFilter::Saved);
    core::Json Patch = MakeTuningPatch(Live, Path, std::move(Value));
    if (InvokeAsPerson("tuning_patch", {{"domain", Name}, {"patch", std::move(Patch)}})) {
        DirtyTuningDomains.insert(Name);
    }
}

bool EditorSession::ImplState::TakeAddedKey(const platform::InputFrame& Keys) {
    if (!AddingKeyTo.has_value()) {
        return false;
    }
    const bool Left =
        ViewportFocused || IsTyping() || Dialog != EditorDialog::None || OpenWindow != EditorWindow::ProjectSettings;
    const auto Pressed = std::ranges::find_if(core::EnumValues<platform::KeyCode>, [&Keys](platform::KeyCode Key) {
        // The left button works the Editor itself, so it is typed as "Mouse Left".
        return Key != platform::KeyCode::Count && Key != platform::KeyCode::MouseLeft && Keys.WasKeyPressed(Key);
    });
    if (!Left && Pressed == core::EnumValues<platform::KeyCode>.end()) {
        return true;
    }
    const std::vector<std::string> Path = std::move(*AddingKeyTo);
    AddingKeyTo.reset();
    StatusBanner.clear();
    ShownTuningRevisions.clear();
    if (Left || *Pressed == platform::KeyCode::Escape) {
        return !Left;
    }
    const auto Row = std::ranges::find(ProjectSettingsRows.Sources, Path, &FieldRowSource::Path);
    const core::Json Name(std::string(core::EnumName(*Pressed)));
    if (Row != ProjectSettingsRows.Sources.end() && !std::ranges::contains(Row->Current.Elements(), Name)) {
        core::Json Names = Row->Current;
        Names.PushBack(Name);
        EditTuning(Row->Owner, Path, std::move(Names));
    }
    return true;
}

void EditorSession::ImplState::RunFieldRowAction(const ui::UiRequestedAction& Action) {
    const FieldRows* const Rows = Action.List == "inspector_rows"_id ? &InspectorRows
        : Action.List == "environment_rows"_id                       ? &EnvironmentRows
        : Action.List == "project_settings_rows"_id                  ? &ProjectSettingsRows
                                                                     : nullptr;
    const FieldRowSource* const Row = Rows != nullptr ? Rows->Find(Action) : nullptr;
    if (Row == nullptr) {
        return;
    }
    if (Action.Action == "editor.field_remove"_id) {
        if (Row->Particle.has_value()) {
            PatchEffect(ParticlePanel::MakeRemoval(*Row->Particle));
        } else if (Row->Entity.has_value()) {
            const core::Json Params{{"uuid", Row->Entity->ToString()}, {"remove_components", {Row->Owner}}};
            if (InvokeAsPerson("entity_patch", Params)) {
                StatusBanner = std::format("Removed {}", Row->Owner);
            }
        }
        return;
    }
    if (Row->OpensRows()) {
        // A search shows every section open, so there is nothing to close until it is cleared.
        FieldSections& Flipped = Rows == &ProjectSettingsRows ? ProjectSections : Sections;
        if (!Flipped.ShowAll) {
            Flipped.Flip(Row->Owner);
            ShownTuningRevisions.clear();
        }
        return;
    }
    if (Row->Kind == FieldRowKind::Button) {
        RunFieldButton(*Row);
        return;
    }
    if (Action.Action == "editor.field_open"_id) {
        OpenValue.Toggle(*Row);
        RevealOpenValue = true;
        return;
    }
    if (Action.Action == "editor.field_key_add"_id) {
        // A second click on the waiting row gives up.
        AddingKeyTo = AddingKeyTo == Row->Path ? std::nullopt : std::optional(Row->Path);
        StatusBanner = AddingKeyTo.has_value()
            ? std::format("Press a key or gamepad button for '{}' (Esc cancels)", Row->Path.back())
            : "";
        ShownTuningRevisions.clear();
        return;
    }
    std::optional<core::Json> Value = Particles.ReadEdit(*Row, Action);
    if (!Value.has_value() || *Value == ParticlePanel::ReadShown(*Row)) {
        return;
    }
    if (Action.Action == "editor.field_slider"_id) {
        BeginPointerDrag(Row->Entity.has_value() ? std::vector{*Row->Entity} : std::vector<core::Uuid>{});
    }
    WriteFieldValue(*Row, *std::move(Value));
}

void EditorSession::ImplState::WriteFieldValue(const FieldRowSource& Row, core::Json Shown) {
    core::Json Changed = core::Json::MakeObject();
    switch (Row.OwnerKind) {
        case FieldOwnerKind::Component:
            if (Row.Entity.has_value()) {
                Changed[Row.Field->JsonKey] = std::move(Shown);
                EditComponent(*Row.Entity, Row.Owner, std::move(Changed));
            }
            return;
        case FieldOwnerKind::Tuning:
            EditTuning(Row.Owner, Row.Path, std::move(Shown));
            return;
        case FieldOwnerKind::Material:
            Changed[Row.Field->JsonKey] = std::move(Shown);
            RunAsPerson("material_patch", {{"path", Row.Owner}, {"fields", std::move(Changed)}});
            return;
        case FieldOwnerKind::Particle:
            PatchEffect(ParticlePanel::MakeEdit(Row, std::move(Shown)));
            return;
    }
}

EditorSession::ImplState::ShownFieldRows EditorSession::ImplState::GetShownFieldRows() const {
    if (OpenWindow == EditorWindow::ProjectSettings) {
        return {.List = "project_settings_rows", .Sources = ProjectSettingsRows.Sources};
    }
    const core::StringId Page = Shell.GetSelectedTab("details");
    if (Page == "environment"_id) {
        return {.List = "environment_rows", .Sources = EnvironmentRows.Sources};
    }
    return {.List = "inspector_rows", .Sources = InspectorRows.Sources};
}

const FieldRowSource* EditorSession::ImplState::FindOpenValueRow() const {
    const std::optional<FieldRowSource>& Open = OpenValue.GetRow();
    if (!Open.has_value()) {
        return nullptr;
    }
    const std::span<const FieldRowSource> Rows = GetShownFieldRows().Sources;
    const auto Found = std::ranges::find_if(Rows, [&Open](const FieldRowSource& Row) {
        return Row.IsSameField(*Open);
    });
    return Found != Rows.end() ? &*Found : nullptr;
}

void EditorSession::ImplState::EditOpenValue(const ui::UiRequestedAction& Action) {
    const FieldRowSource* const Row = FindOpenValueRow();
    if (Row == nullptr) {
        return;
    }
    std::optional<core::Json> Shown = OpenValue.ReadEdit(Action);
    if (Shown.has_value() && *Shown != ParticlePanel::ReadShown(*Row)) {
        WriteFieldValue(*Row, *std::move(Shown));
    }
}

void EditorSession::ImplState::UpdateOpenValue() {
    const FieldRowSource* const Row = FindOpenValueRow();
    if (Row == nullptr) {
        OpenValue.Close();
    } else {
        const core::Json Shown = ParticlePanel::ReadShown(*Row);
        Shell.MoveNode(
            "value_editor",
            OpenWindow == EditorWindow::ProjectSettings ? "project_settings_page" : "details"
        );
        OpenValue.SetValue(Shown);
        if (RevealOpenValue && Shell.FindNode("value_editor").has_value()) {
            // The height of the row files (engine://editor/ui/field_rows/).
            constexpr f32 RowPixels = 24.0f;
            const ShownFieldRows Rows = GetShownFieldRows();
            const f32 Top = static_cast<f32>(Row - Rows.Sources.data()) * RowPixels;
            Shell.ScrollIntoView(Rows.List, Top, Top + RowPixels);
            RevealOpenValue = false;
        }
        const bool Reachable = !MenuOpen && Dialog == EditorDialog::None &&
            (OpenWindow == EditorWindow::None || OpenWindow == EditorWindow::ProjectSettings);
        std::optional<core::Json> Dragged = OpenValue.FollowPointer(Shell, PointerDown && Reachable);
        if (Dragged.has_value() && *Dragged != Shown) {
            BeginPointerDrag(Row->Entity.has_value() ? std::vector{*Row->Entity} : std::vector<core::Uuid>{});
            WriteFieldValue(*Row, *std::move(Dragged));
            // The first change can add rows above, such as the one that resets an effect.
            RevealOpenValue = true;
        }
    }
    OpenValue.Show(Shell);
}

void EditorSession::ImplState::RunFieldButton(const FieldRowSource& Row) {
    switch (Row.OwnerKind) {
        case FieldOwnerKind::Tuning:
            SaveTuning(Row.Owner);
            return;
        case FieldOwnerKind::Material:
            if (Row.Button == FieldButton::Reset) {
                RunAsPerson("material_reset", {{"path", Row.Owner}});
            } else if (const core::Result<core::Json> Saved = InvokeAsPerson("material_save", {{"path", Row.Owner}})) {
                StatusBanner = std::format("Saved {}", Saved->StringOr("file"));
            }
            return;
        case FieldOwnerKind::Particle:
            RunEffectButton(Row);
            return;
        case FieldOwnerKind::Component:
            if (Row.Entity.has_value()) {
                EditComponent(*Row.Entity, Row.Owner, core::Json::MakeObject());
            }
            return;
    }
}

void EditorSession::ImplState::AddMaterialRows() {
    asset::AssetManager& Assets = RuntimePtr->GetAssetManager();
    const std::vector<std::string> SelectedMaterials =
        ListEntityMaterials(Assets, RuntimePtr->GetWorld(), Selection.GetActive());
    constexpr std::string_view Header = "Materials";
    if (SelectedMaterials.empty() ||
        !InspectorRows.AddHeader(Header, std::format("Materials ({})", SelectedMaterials.size()), Sections)) {
        return;
    }
    const std::shared_ptr<const render::MaterialOverrideMap> Overrides = RuntimePtr->GetMaterialOverrides();
    for (const std::string& Path : SelectedMaterials) {
        const asset::MaterialLease Lease = Assets.LoadMaterialAsync(Path);
        const asset::MaterialAssetPtr Material = Lease.HoldsSlot() ? Assets.GetMaterial(Lease.Get()) : nullptr;
        if (Material == nullptr) {
            continue;
        }
        const asset::MaterialBinaryDescription* Live = nullptr;
        if (Overrides) {
            const auto Found = Overrides->find(Path);
            Live = Found != Overrides->end() ? &Found->second : nullptr;
        }
        const std::string_view Name =
            Material->SourceName.empty() ? FileName(Path) : std::string_view(Material->SourceName);
        const std::string Label = std::format("{}{}", Name, Live != nullptr ? "  ·  changed" : "");
        if (!InspectorRows.AddGroup(std::format("{}/{}", Header, Path), Label, Sections)) {
            continue;
        }
        const asset::MaterialLook Look = asset::ReadMaterialLook(Live != nullptr ? *Live : Material->Description);
        InspectorRows.AddFields(
            FieldSection{.Section = std::string(Header), .OwnerKind = FieldOwnerKind::Material, .Owner = Path},
            asset::MaterialLook::DescribeType(),
            &Look
        );
        if (Live != nullptr) {
            InspectorRows.AddButton(FieldOwnerKind::Material, Path, FieldButton::Save, "Save to the cook file");
            InspectorRows.AddButton(FieldOwnerKind::Material, Path, FieldButton::Reset, "Reset to cooked");
        }
    }
}

void EditorSession::ImplState::BeginPointerDrag(std::vector<core::Uuid> Held) {
    if (PointerDragging) {
        return;
    }
    PointerDragging = true;
    Commands->GetUndoStack().BeginGroup(agent::EditSource::Human(), std::move(Held));
}

void EditorSession::ImplState::EndPointerDrag() {
    Particles.EndDrag();
    if (PointerDragging) {
        PointerDragging = false;
        Commands->GetUndoStack().EndGroup(agent::EditSource::Human());
    }
}

void EditorSession::ImplState::UpdateOutputLogRows() {
    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    const u64 Last = History.GetLastSequence();
    if (OutputLogShownSequence == Last) {
        return;
    }
    OutputLogShownSequence = Last;
    constexpr usize ShownLines = 500;
    const core::LogHistoryReadResult Read = History.Read(OutputLogClearedAfter, core::LogLevel::Info, ShownLines);
    EditorShellResource& State = Shell.GetResource();
    State.OutputLogRows.clear();
    State.OutputLogRows.reserve(Read.Entries.size());
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        std::string Line = std::format("[{}] {}", core::Logger::CategoryToString(Entry.Category), Entry.Message);
        std::ranges::replace(Line, '\n', ' ');
        const char* Style = Entry.Level >= core::LogLevel::Error ? "editor_error"
            : Entry.Level == core::LogLevel::Warn                ? "editor_question"
                                                                 : "editor_body";
        State.OutputLogRows.push_back(EditorReportItem{.Label = std::move(Line), .Style = Style});
    }
    const u64 Older = Read.OmittedCount + Read.DroppedCount;
    State.OutputLogNote = Older > 0u ? std::format("Newest {} lines", State.OutputLogRows.size()) : std::string();
}

void EditorSession::ImplState::ToggleVisibility(const ui::UiRequestedAction& Action) {
    const std::vector<EditorEntityItem>& Rows = Shell.GetResource().Entities;
    if (!Action.Item.has_value() || *Action.Item >= Rows.size()) {
        return;
    }
    if (!EffectPath.empty()) {
        ToggleEmitter(Rows[*Action.Item].Name);
        return;
    }
    world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Rows[*Action.Item].Target);
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    const auto* Visibility = WorldRef.TryGet<world::VisibilityComponent>(Entity);
    const bool Hidden = Visibility != nullptr && Visibility->Value == world::Visibility::Hidden;
    // Through entity_patch, the edit command agents use (AGENTS.md rule `shared-editor-commands`).
    const core::Json Params{
        {"uuid", WorldRef.GetUuid(Entity).ToString()},
        {"components",
         core::Json{
             {world::VisibilityComponent::DescribeType().Name, core::Json{{"value", Hidden ? "Inherited" : "Hidden"}}}
         }},
    };
    if (core::Result<core::Json> Patched = Commands->Invoke("entity_patch", Params, agent::EditSource::Human());
        !Patched) {
        StatusBanner = std::format("Visibility: {}", Patched.error().Message);
    }
}

bool EditorSession::ImplState::RunPanelAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.outliner_search"_id) {
        OutlinerSearch = Action.Text;
    } else if (Action.Action == "editor.details_search"_id) {
        DetailsSearch = Action.Text;
        Sections.ShowAll = !DetailsSearch.empty();
    } else if (Action.Action == "editor.toggle_visibility"_id) {
        ToggleVisibility(Action);
    } else if (Action.Action == "editor.toggle_children"_id) {
        ToggleChildren(Action);
    } else if (Action.Action == "editor.changes_pick"_id) {
        if (const std::optional<core::Uuid> Entity = UnsavedChanges.FindEntity(Action)) {
            Selection.Set(RuntimePtr->GetWorld().FindEntityByUuid(*Entity));
        }
    } else if (UnsavedChanges.RunAction(Action, *Commands, StatusBanner)) {
        return true;
    } else if (const std::optional<TimelineRequest> Request = Timeline.RunAction(Action)) {
        RunTimelineRequest(*Request);
    } else if (Action.Action == "editor.output_log_clear"_id) {
        OutputLogClearedAfter = RuntimePtr->GetLogHistory().GetLastSequence();
        OutputLogShownSequence.reset();
    } else {
        return false;
    }
    return true;
}

}  // namespace plana::editor
