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
            .Field("ButtonStyle", &EditorEntityItem::ButtonStyle)
            .Field("Dragged", &EditorEntityItem::Dragged)
            .Field("Indent", &EditorEntityItem::Indent)
            .Field("HasChildren", &EditorEntityItem::HasChildren)
            .Field("Arrow", &EditorEntityItem::Arrow)
            .Field("ArrowStyle", &EditorEntityItem::ArrowStyle)
            .Field("KindIcon", &EditorEntityItem::KindIcon)
            .Field("VisibilityIcon", &EditorEntityItem::VisibilityIcon)
            .Field("VisibilityStyle", &EditorEntityItem::VisibilityStyle)
            .Field("HasEye", &EditorEntityItem::HasEye)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorOutlinerResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorOutlinerResource>("What the Outliner page shows")
            .Field("Entities", &EditorOutlinerResource::Entities)
            .Field("Search", &EditorOutlinerResource::Search)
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

// Every word of the search is in the entity's name or in the name of one of its components.
bool MatchesWords(const world::World& WorldRef, world::EntityId Entity, std::string_view Search) {
    const std::string Label = EntityLabel(WorldRef, Entity);
    return std::ranges::all_of(std::views::split(Search, ' '), [&](const auto& Letters) {
        const std::string_view Word(Letters);
        return MatchesSearch(Label, Word) ||
            std::ranges::any_of(WorldRef.GetEntityComponentPools(Entity), [Word](const world::IComponentPool* Pool) {
                   const core::TypeDescriptor& Type = Pool->GetTypeDescriptor();
                   // Nearly every entity has these two.
                   const bool Telling = Type.Name != "Name" && Type.Name != "Transform" && !Type.RuntimeOnly;
                   return Telling && MatchesSearch(Type.Name, Word);
               });
    });
}

// The matching entities with the ones they are attached to, so a match is found where it belongs.
EntityTree BuildEntityTree(
    const world::World& WorldRef,
    std::span<const world::EntityId> Entities,
    std::string_view Search
) {
    EntityTree Tree;
    std::unordered_set<u32> Listed;
    for (const world::EntityId Entity : Entities) {
        if (!Search.empty() && !MatchesWords(WorldRef, Entity, Search)) {
            continue;
        }
        Tree.Matches.insert(Entity.Index);
        for (world::EntityId Above = Entity; WorldRef.IsAlive(Above) && Listed.insert(Above.Index).second;) {
            Above = world::ParentOf(WorldRef, Above);
        }
    }
    for (const world::EntityId Entity : Entities) {
        if (Listed.contains(Entity.Index)) {
            const world::EntityId Parent = world::ParentOf(WorldRef, Entity);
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

bool IsHiddenItself(const world::World& WorldRef, world::EntityId Entity) {
    const auto* const Visibility = WorldRef.TryGet<world::VisibilityComponent>(Entity);
    return Visibility != nullptr && Visibility->Value == world::Visibility::Hidden;
}

// A sky or a sound works whether it is hidden or not.
bool CanBeHidden(const world::World& WorldRef, world::EntityId Entity, bool HasChildren) {
    const bool OnlyUnseen = WorldRef.Has<world::EnvironmentComponent>(Entity) ||
        (WorldRef.Has<world::AmbientSoundComponent>(Entity) && !WorldRef.Has<world::MeshComponent>(Entity));
    return HasChildren || !OnlyUnseen;
}

}  // namespace

ShellPanel OutlinerPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/outliner.ui.json",
        .Parent = "outliner",
        .RegisterResource = &RegisterPanelResource<EditorOutlinerResource>,
    };
}

void OutlinerPanel::Update() {
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    std::vector<world::EntityId> Entities = WorldRef.GetAliveEntitiesSorted();
    if (const world::EntityId Root = Editor.RuntimePtr->FindOpenPrefabRoot(); Root.IsValid() && !RootOpened) {
        RootOpened = true;
        OpenEntities.insert(WorldRef.GetUuid(Root));
        if (!WorldRef.IsAlive(Editor.Selection.GetActive())) {
            Editor.Selection.Set(Root);
        }
    }
    // What the game or the preview stage made is not part of what is edited.
    if (!Editor.RuntimePtr->HasPlayStarted()) {
        std::erase_if(Entities, [&WorldRef](world::EntityId Entity) {
            return WorldRef.IsSpawnedAtRuntime(Entity);
        });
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
        const bool Selected = Editor.Selection.Contains(Entity);
        Row.Style = Selected ? "editor_selected" : "row";
        Row.ButtonStyle = Selected ? "editor_item_selected" : "editor_item";
        constexpr u32 IndentPixels = 14;
        Row.Indent = std::format("{}px", Depth * IndentPixels);
        Row.HasChildren = HasChildren;
        // A search shows every match, so its arrows do nothing.
        Row.Arrow = Open ? "editor.icon.open" : "editor.icon.closed";
        Row.ArrowStyle = Search.empty() ? "editor_icon_muted" : "editor_icon_disabled";
        Row.KindIcon = PickKindIcon(WorldRef, Entity, HasChildren);
        const bool HiddenAbove = !IsHiddenItself(WorldRef, Entity) && !world::IsShown(WorldRef, Entity);
        Row.VisibilityIcon =
            HiddenAbove || IsHiddenItself(WorldRef, Entity) ? "editor.icon.eye_off" : "editor.icon.eye";
        Row.VisibilityStyle = HiddenAbove ? "editor_icon_disabled" : "editor_icon_muted";
        Row.HasEye = CanBeHidden(WorldRef, Entity, HasChildren);
    }
    Rows.resize(Shown);
    State.Search = Search;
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
    State.Search = Search;
    for (const core::Json& Ordered : Effect.Root["EmitterOrder"].Elements()) {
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
        {{"effect", FileName(Effect.Path)}, {"count", Effect.Root["EmitterOrder"].Size()}}
    );
}

void OutlinerPanel::OpenAncestorsOfNewSelection() {
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId Active = Editor.Selection.GetActive();
    if (Editor.Selection.GetPickCount() == RevealedPick || !WorldRef.IsAlive(Active)) {
        return;
    }
    for (world::EntityId Above = world::ParentOf(WorldRef, Active); WorldRef.IsAlive(Above);
         Above = world::ParentOf(WorldRef, Above)) {
        OpenEntities.insert(WorldRef.GetUuid(Above));
    }
}

void OutlinerPanel::ScrollToNewSelection() {
    if (std::exchange(RevealedPick, Editor.Selection.GetPickCount()) == Editor.Selection.GetPickCount()) {
        return;
    }
    const world::EntityId Active = Editor.Selection.GetActive();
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

void OutlinerPanel::ToggleChildren(usize Row) {
    const std::vector<EditorEntityItem>& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    // A search lists every match, so there is nothing to close until it is cleared.
    if (!Search.empty() || Row >= Rows.size()) {
        return;
    }
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId Entity = WorldRef.Resolve(Rows[Row].Target);
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    if (const core::Uuid Id = WorldRef.GetUuid(Entity); OpenEntities.erase(Id) == 0u) {
        OpenEntities.insert(Id);
    }
}

bool OutlinerPanel::IsRowOpen(usize Row) const {
    const EditorEntityItem& Item = Editor.Shell.GetResource<EditorOutlinerResource>().Entities[Row];
    return Item.HasChildren && (!Search.empty() || OpenEntities.contains(Item.Target.Id));
}

void OutlinerPanel::SelectAll() {
    std::vector<world::EntityId> All;
    for (const EditorEntityItem& Row : Editor.Shell.GetResource<EditorOutlinerResource>().Entities) {
        if (Row.Matches) {
            All.push_back(Editor.RuntimePtr->GetWorld().Resolve(Row.Target));
        }
    }
    Editor.Selection.SetRange(std::move(All));
}

void OutlinerPanel::WalkRows(const platform::InputFrame& Input, f64 DeltaSec) {
    using platform::KeyCode;
    const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    const bool Shift = Input.IsKeyDown(KeyCode::LeftShift) || Input.IsKeyDown(KeyCode::RightShift);
    const bool Up = UpKey.Fires(Input, KeyChord{.Key = KeyCode::Up, .Shift = Shift}, DeltaSec);
    const bool Down = DownKey.Fires(Input, KeyChord{.Key = KeyCode::Down, .Shift = Shift}, DeltaSec);
    const auto PickNearest = [&](usize Row, bool Before) {
        for (; Row < Rows.size(); Row += Before ? static_cast<usize>(-1) : 1u) {
            if (Rows[Row].Matches) {
                SelectRow(Row, Input);
                return;
            }
        }
    };
    if (WasChordPressed(Input, KeyChord{.Key = KeyCode::Home, .Shift = Shift})) {
        PickNearest(0u, false);
    } else if (WasChordPressed(Input, KeyChord{.Key = KeyCode::End, .Shift = Shift})) {
        PickNearest(Rows.size() - 1u, true);
    }
    const std::optional<usize> Row = FindListedRow(Editor.Selection.GetActive());
    if (!Row.has_value()) {
        if (Up || Down) {
            PickNearest(0u, false);
        }
        return;
    }
    if (Up) {
        PickNearest(*Row - 1u, true);
    } else if (Down) {
        PickNearest(*Row + 1u, false);
    } else if (WasChordPressed(Input, KeyChord{.Key = KeyCode::Right})) {
        if (!IsRowOpen(*Row) && Rows[*Row].HasChildren) {
            ToggleChildren(*Row);
        } else if (IsRowOpen(*Row)) {
            PickNearest(*Row + 1u, false);
        }
    } else if (WasChordPressed(Input, KeyChord{.Key = KeyCode::Left})) {
        const world::World& World = Editor.RuntimePtr->GetWorld();
        if (IsRowOpen(*Row) && Search.empty()) {
            ToggleChildren(*Row);
        } else if (
            const world::EntityId Parent = world::ParentOf(World, Editor.Selection.GetActive()); World.IsAlive(Parent)
        ) {
            Editor.Selection.Set(Parent);
        }
    }
}

void OutlinerPanel::SelectRow(usize Row, const platform::InputFrame& Keys) {
    const world::EntityId Picked =
        Editor.RuntimePtr->GetWorld().Resolve(Editor.Shell.GetResource<EditorOutlinerResource>().Entities[Row].Target);
    if (Keys.IsKeyDown(platform::KeyCode::MouseRight) && Editor.Selection.Contains(Picked)) {
        return;  // the menu is for everything selected
    }
    const SelectionChange Change = ReadSelectionChange(Keys);
    if (Change == SelectionChange::Toggle) {
        Editor.Selection.Toggle(Picked);
        return;
    }
    if (Change == SelectionChange::Replace || !Editor.Selection.GetAnchor().IsValid()) {
        Editor.Selection.Set(Picked);
        return;
    }
    const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    const usize Anchor = FindListedRow(Editor.Selection.GetAnchor()).value_or(Row);
    std::vector<world::EntityId> Range;
    for (usize Index = std::min(Anchor, Row); Index <= std::max(Anchor, Row); ++Index) {
        const world::EntityId Entity = Editor.RuntimePtr->GetWorld().Resolve(Rows[Index].Target);
        if (Rows[Index].Matches && Entity != Picked) {
            Range.push_back(Entity);
        }
    }
    Range.push_back(Picked);
    Editor.Selection.SetRange(std::move(Range));
}

std::optional<usize> OutlinerPanel::FindListedRow(world::EntityId Entity) const {
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
    for (; WorldRef.IsAlive(Entity); Entity = world::ParentOf(WorldRef, Entity)) {
        const auto Found = std::ranges::find_if(Rows, [Entity](const EditorEntityItem& Item) {
            return Item.Target.Entity == Entity;
        });
        if (Found != Rows.end()) {
            return static_cast<usize>(Found - Rows.begin());
        }
    }
    return std::nullopt;
}

void OutlinerPanel::ShowNewScene() {
    Search.clear();
    ValueBeforeHiding.clear();
    RootOpened = false;
}

void OutlinerPanel::ToggleVisibility(world::EntityId Entity) {
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    if (!WorldRef.IsAlive(Entity)) {
        return;
    }
    const bool Show = IsHiddenItself(WorldRef, Entity);
    if (!Show && !world::IsShown(WorldRef, Entity)) {
        Editor.ShowStatus(
            Editor.Translate("editor.status.hidden_by_parent", {{"name", EntityLabel(WorldRef, Entity)}})
        );
        return;
    }
    if (!Editor.Selection.Contains(Entity)) {
        SetVisibility(Entity, Show);
        return;
    }
    const std::vector<world::EntityId> Selected(Editor.Selection.GetAll().begin(), Editor.Selection.GetAll().end());
    Editor.RunAsOneStep([&] {
        for (const world::EntityId Each : Selected) {
            if (WorldRef.IsAlive(Each) && IsHiddenItself(WorldRef, Each) == Show) {
                SetVisibility(Each, Show);
            }
        }
    });
}

void OutlinerPanel::SetVisibility(world::EntityId Entity, bool Shown) {
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const core::Uuid Id = WorldRef.GetUuid(Entity);
    const auto* const Now = WorldRef.TryGet<world::VisibilityComponent>(Entity);
    if (!Shown) {
        ValueBeforeHiding[Id] = Now != nullptr ? Now->Value : world::Visibility::Inherited;
    }
    const auto Before = ValueBeforeHiding.find(Id);
    const world::Visibility Value = !Shown  ? world::Visibility::Hidden
        : Before != ValueBeforeHiding.end() ? Before->second
                                            : world::Visibility::Inherited;
    // Through entity_patch, the edit command agents use (AGENTS.md rule `shared-editor-commands`).
    const core::Json Params{
        {"Uuid", Id.ToString()},
        {"Components",
         core::Json{
             {world::VisibilityComponent::DescribeType().Name,
              core::Json{{"Value", core::FieldCodec<world::Visibility>::ToJson(Value)}}}
         }},
    };
    if (core::Result<core::Json> Patched = Editor.Commands->Invoke("entity_patch", Params, agent::EditSource::Person());
        !Patched) {
        Editor.ShowError(Editor.Translate("editor.status.visibility_failed", {{"reason", Patched.error().Message}}));
        return;
    }
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, Entity);
        Instance.has_value() && Instance->LiveInstanceCount > 1u) {
        Editor.ShowStatus(Editor.Translate(
            "editor.status.visibility_instances",
            {{"prefab", FileName(Instance->Prefab.GetPath())}, {"count", Instance->LiveInstanceCount}}
        ));
    } else if (!Shown) {
        Editor.ShowStatus(Editor.Translate("editor.status.hidden", {{"name", EntityLabel(WorldRef, Entity)}}));
    }
}

void OutlinerPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.outliner_search"_id) {
        Search = Action.Text;
        // The selected row may be listed again.
        RevealedPick = 0;
        const auto& Rows = Editor.Shell.GetResource<EditorOutlinerResource>().Entities;
        const auto First = std::ranges::find_if(Rows, &EditorEntityItem::Matches);
        if (Action.Value.TextEdit == core::UiTextEdit::Submitted && !Search.empty() && First != Rows.end()) {
            Editor.Selection.Set(Editor.RuntimePtr->GetWorld().Resolve(First->Target));
        }
    } else if (Action.Action == "editor.toggle_children"_id) {
        ToggleChildren(Action.Item.value_or(Editor.Shell.GetResource<EditorOutlinerResource>().Entities.size()));
    }
}

}  // namespace plana::editor
