#include "OutlinerPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "EditorContext.h"
#include "EntityRows.h"
#include "FieldRows.h"
#include "ParticlePanel.h"
#include "plana/agent/EditSource.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Sound.h"

namespace plana::editor {

const core::TypeDescriptor& EditorEntityItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorEntityItem>("One row of the Editor's Outliner")
            .Field("Text", &EditorEntityItem::Text)
            .Field("TextStyle", &EditorEntityItem::TextStyle)
            .Field("Style", &EditorEntityItem::Style)
            .Field("Dragged", &EditorEntityItem::Dragged)
            .Field("Indent", &EditorEntityItem::Indent)
            .Field("HasChildren", &EditorEntityItem::HasChildren)
            .Field("Arrow", &EditorEntityItem::Arrow)
            .Field("KindIcon", &EditorEntityItem::KindIcon)
            .Field("VisibilityIcon", &EditorEntityItem::VisibilityIcon)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorOutlinerResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorOutlinerResource>("What the Outliner page shows")
            .Field("Entities", &EditorOutlinerResource::Entities)
            .Field("Count", &EditorOutlinerResource::Count)
            .Build();
    return Descriptor;
}

namespace {

// What the Outliner lists: the entities attached to nothing, and under each entity's index the ones attached to it.
struct EntityTree {
    std::vector<world::EntityId> Roots;
    std::unordered_map<u32, std::vector<world::EntityId>> Children;
    std::unordered_set<u32> Matches;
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
        Tree.Matches.insert(Entity.Index);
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
    if (WorldRef.Has<world::PointLightComponent>(Entity) || WorldRef.Has<world::RectLightComponent>(Entity) ||
        WorldRef.Has<world::SpotLightComponent>(Entity)) {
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

}  // namespace

ShellPanel OutlinerPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.attach_entity"_id,
        "editor.deselect"_id,
        "editor.select_entity"_id,
        "editor.toggle_children"_id,
        "editor.toggle_visibility"_id,
        "editor.outliner_search"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/outliner.ui.json",
        .Parent = "outliner",
        .RegisterResource = &RegisterPanelResource<EditorOutlinerResource>,
        .Actions = Actions,
    };
}

void OutlinerPanel::Update() {
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    std::vector<world::EntityId> Entities = WorldRef.GetAliveEntitiesSorted();
    if (const world::EntityId Root = Editor.RuntimePtr->FindOpenPrefabRoot(); Root.IsValid()) {
        if (!InitialSelectionDone) {
            OpenEntities.insert(WorldRef.GetUuid(Root));
        }
    }
    // What the game or the preview stage made is not part of what is edited.
    if (!Editor.RuntimePtr->HasPlayStarted()) {
        std::erase_if(Entities, [&WorldRef](world::EntityId Entity) {
            return WorldRef.IsSpawnedAtRuntime(Entity);
        });
    }
    if (!InitialSelectionDone && !WorldRef.IsAlive(Editor.Selection.GetActive()) && !Entities.empty()) {
        Editor.Selection.Set(Entities.front());
        InitialSelectionDone = true;
    }
    OpenAncestorsOfNewSelection();
    const EntityTree Tree = BuildEntityTree(WorldRef, Entities, Search);
    auto& State = Editor.Shell.GetResource<EditorOutlinerResource>();
    auto& Rows = State.Entities;
    usize Shown = 0;
    const world::SceneEditSet& Edits = Editor.RuntimePtr->GetSceneEdits();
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
        const bool Open = HasChildren && (!Search.empty() || OpenEntities.contains(WorldRef.GetUuid(Entity)));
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
            Row.Dragged = Row.Target.Id.ToString();
        }
        Row.Matches = Tree.Matches.contains(Entity.Index);
        Row.TextStyle = !Row.Matches              ? "editor_muted"
            : WorldRef.IsSpawnedAtRuntime(Entity) ? "editor_question"
                                                  : "editor_body";
        Row.Text = EntityLabel(WorldRef, Entity);
        if (!Edits.IsEmpty() && Edits.FindEntityEdits(WorldRef.GetUuid(Entity)) != nullptr) {
            Row.Text += UnsavedMark;
        }
        Row.Style = Editor.Selection.Contains(Entity) ? "editor_selected" : "row";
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
    const std::string& ScenePath = Editor.RuntimePtr->GetLoadedScenePath();
    const std::string Scene = std::format(
        "{}{}",
        ScenePath.empty() ? Editor.Translate("editor.outliner.no_scene") : std::string(FileName(ScenePath)),
        Edits.IsEmpty() ? std::string_view{} : UnsavedMark
    );
    State.Count = Editor.Translate(
        Search.empty() ? "editor.outliner.entities" : "editor.outliner.found_entities",
        {{"scene", Scene}, {"count", Entities.size()}, {"found", Tree.Matches.size()}}
    );
}

void OutlinerPanel::Update(const OpenParticleEffect& Effect) {
    auto& State = Editor.Shell.GetResource<EditorOutlinerResource>();
    State.Entities.clear();
    for (const core::Json& Ordered : Effect.Root["emitter_order"].Elements()) {
        const std::string Name = Ordered.IsString() ? *Ordered.AsString() : std::string();
        if (!MatchesSearch(Name, Search)) {
            continue;
        }
        State.Entities.push_back(
            EditorEntityItem{
                .Name = Name,
                .Text = Name,
                .Style = Name == Effect.SelectedEmitter ? "editor_selected" : "row",
                .VisibilityIcon =
                    std::ranges::contains(Effect.HiddenEmitters, Name) ? "editor.icon.eye_off" : "editor.icon.eye",
            }
        );
    }
    State.Count = Editor.Translate(
        "editor.outliner.emitters",
        {{"effect", FileName(Effect.Path)}, {"count", Effect.Root["emitter_order"].Size()}}
    );
}

void OutlinerPanel::OpenAncestorsOfNewSelection() {
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId Active = Editor.Selection.GetActive();
    if (Active == RevealedEntity || !WorldRef.IsAlive(Active)) {
        return;
    }
    for (world::EntityId Above = ParentOf(WorldRef, Active); WorldRef.IsAlive(Above);
         Above = ParentOf(WorldRef, Above)) {
        OpenEntities.insert(WorldRef.GetUuid(Above));
    }
}

void OutlinerPanel::ScrollToNewSelection() {
    const world::EntityId Active = Editor.Selection.GetActive();
    if (Active == RevealedEntity) {
        return;
    }
    RevealedEntity = Active;
    const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    const auto Row = std::ranges::find_if(Rows, [Active](const EditorEntityItem& Item) {
        return Item.Target.Entity == Active;
    });
    if (Row != Rows.end()) {
        // The row file's height (engine://editor/ui/entity_row.ui.json).
        constexpr f32 RowPixels = 22.0f;
        const f32 Top = static_cast<f32>(Row - Rows.begin()) * RowPixels;
        Editor.Shell.ScrollIntoView("outliner_rows", Top, Top + RowPixels);
    }
}

const EditorEntityItem* OutlinerPanel::FindRow(const ui::UiRequestedAction& Action) const {
    const std::vector<EditorEntityItem>& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    return Action.Item.has_value() && *Action.Item < Rows.size() ? &Rows[*Action.Item] : nullptr;
}

void OutlinerPanel::ToggleChildren(const ui::UiRequestedAction& Action) {
    const std::vector<EditorEntityItem>& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    // A search lists every match, so there is nothing to close until it is cleared.
    if (!Search.empty() || !Action.Item.has_value() || *Action.Item >= Rows.size()) {
        return;
    }
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Rows[*Action.Item].Target);
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    if (const core::Uuid Id = WorldRef.GetUuid(Entity); OpenEntities.erase(Id) == 0u) {
        OpenEntities.insert(Id);
    }
}

void OutlinerPanel::SelectRow(usize Row, const platform::InputFrame& Keys) {
    const world::EntityId Picked =
        Editor.RuntimePtr->GetWorld().Resolve(Editor.Shell.GetResource<EditorOutlinerResource>().Entities[Row].Target);
    const SelectionChange Change = ReadSelectionChange(Keys);
    if (Change == SelectionChange::Toggle) {
        Editor.Selection.Toggle(Picked);
        return;
    }
    const world::EntityId Active = Editor.Selection.GetActive();
    if (Change == SelectionChange::Replace) {
        Editor.Selection.Set(Picked);
        return;
    }
    const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    const auto From = std::ranges::find_if(Rows, [Active](const EditorEntityItem& Item) {
        return Item.Target.Entity == Active;
    });
    const usize Anchor = From != Rows.end() ? static_cast<usize>(From - Rows.begin()) : Row;
    for (usize Index = std::min(Anchor, Row); Index <= std::max(Anchor, Row); ++Index) {
        if (Rows[Index].Matches) {
            Editor.Selection.Add(Editor.RuntimePtr->GetWorld().Resolve(Rows[Index].Target));
        }
    }
    Editor.Selection.Add(Picked);
}

void OutlinerPanel::ToggleVisibility(const EditorEntityItem& Row) {
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Row.Target);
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
    if (core::Result<core::Json> Patched = Editor.Commands->Invoke("entity_patch", Params, agent::EditSource::Human());
        !Patched) {
        Editor.StatusBanner =
            Editor.Translate("editor.status.visibility_failed", {{"reason", Patched.error().Message}});
        return;
    }
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, Entity);
        Instance.has_value() && Instance->LiveInstanceCount > 1u) {
        Editor.StatusBanner = Editor.Translate(
            "editor.status.visibility_instances",
            {{"prefab", FileName(Instance->Prefab.GetPath())}, {"count", Instance->LiveInstanceCount}}
        );
    }
}

bool OutlinerPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.outliner_search"_id) {
        Search = Action.Text;
    } else if (Action.Action == "editor.toggle_children"_id) {
        ToggleChildren(Action);
    } else {
        return false;
    }
    return true;
}

}  // namespace plana::editor
