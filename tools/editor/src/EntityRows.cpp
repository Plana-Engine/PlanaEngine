#include "EntityRows.h"

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <utility>

#include "EntitySelection.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/UndoStack.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

std::string_view FileName(std::string_view Path) {
    return Path.substr(Path.find_last_of('/') + 1u);
}

// What a person calls the entity: its name, or its index while it has none.
std::string EntityLabel(const world::World& WorldRef, world::EntityId Entity) {
    const auto* Name = WorldRef.TryGet<world::NameComponent>(Entity);
    return Name != nullptr && !Name->Name.empty() ? Name->Name : std::format("Entity #{}", Entity.Index);
}

core::Json ReadStartValues(const world::World& WorldRef, world::EntityId Entity, const world::IComponentPool& Pool) {
    core::Json Values = Pool.SerializeDefaultJson();
    const std::optional<world::PrefabInstanceInfo> Instance = world::FindPrefabInstanceOf(WorldRef, Entity);
    if (!Instance.has_value()) {
        return Values;
    }
    const std::shared_ptr<const world::PrefabTemplate> Template = WorldRef.GetPrefabs().Find(Instance->Prefab);
    if (Template == nullptr) {
        return Values;
    }
    const auto Part = std::ranges::find(Template->Entities, Instance->LocalUuid, &world::PrefabEntity::LocalUuid);
    if (Part == Template->Entities.end()) {
        return Values;
    }
    const core::Json Components =
        world::MakePrefabInstanceComponents(WorldRef, *Template, *Part, WorldRef.GetUuid(Instance->Root));
    for (const auto& [Key, Value] : Components[Pool.GetTypeDescriptor().Name].Members()) {
        Values[Key] = Value;
    }
    return Values;
}

bool HasPrefabInstanceAbove(const world::World& WorldRef, world::EntityId Entity) {
    for (world::EntityId Above = world::ParentOf(WorldRef, Entity); WorldRef.IsAlive(Above);
         Above = world::ParentOf(WorldRef, Above)) {
        if (WorldRef.Has<world::PrefabComponent>(Above)) {
            return true;
        }
    }
    return false;
}

namespace {

void MarkUnsaved(const EditorContext& Editor, EditorFieldItem& Item, bool ByAgent) {
    Item.Label += ByAgent ? " * AI" : UnsavedMark;
    Item.LabelStyle = "editor_question";
    Item.Tip =
        Editor.Translate(ByAgent ? "editor.details.not_saved_by_ai" : "editor.details.not_saved", {{"tip", Item.Tip}});
}

}  // namespace

void MarkUnsavedFields(const EditorContext& Editor, FieldRows& Rows, usize First) {
    const world::SceneEditSet& SceneEdits = std::as_const(*Editor.RuntimePtr).GetSceneEdits();
    for (usize Index = First; Index < Rows.Items.size(); ++Index) {
        const FieldRowSource& Source = Rows.Sources[Index];
        if (Source.Kind != FieldRowKind::Field || !Source.Entity.has_value()) {
            continue;
        }
        const world::SceneEditSet::EntityEdits* const Edits = SceneEdits.FindEntityEdits(*Source.Entity);
        // Every field of a new entity is unsaved, which its title says once.
        if (Edits == nullptr || Edits->Kind == world::EntityEditKind::Spawned) {
            continue;
        }
        const bool IsName = Source.Owner == world::NameComponent::DescribeType().Name;
        const auto Changed = Edits->ChangedFields.find(Source.Owner);
        const bool Unsaved = IsName
            ? Edits->Name.has_value()
            : Changed != Edits->ChangedFields.end() && Changed->second.Contains(Source.Field->Name);
        if (!Unsaved) {
            continue;
        }
        const agent::EditSource* const LastEditor = Editor.Commands->GetUndoStack().FindLastEditor(
            *Editor.RuntimePtr,
            *Source.Entity,
            IsName ? std::string_view{} : std::string_view(Source.Owner),
            Source.Field->Name
        );
        const bool ByAgent = LastEditor != nullptr && LastEditor->GetKind() == agent::EditSource::Kind::Agent;
        MarkUnsaved(Editor, Rows.Items[Index], ByAgent);
    }
}

void MarkUnsavedTuningFields(
    const EditorContext& Editor,
    FieldRows& Rows,
    usize First,
    const world::TuningSlot& Slot,
    const core::Json& Unsaved
) {
    for (usize Index = First; Index < Rows.Items.size(); ++Index) {
        const FieldRowSource& Source = Rows.Sources[Index];
        const bool HoldsValue = Source.Kind == FieldRowKind::Field || Source.Kind == FieldRowKind::Keys;
        if (HoldsValue && !Source.Path.empty() && Unsaved.Contains(Source.Path.front()) &&
            (Source.Path.size() == 1u || ReadAtPath(Slot.Saved, Source.Path) != Source.Current)) {
            MarkUnsaved(Editor, Rows.Items[Index], false);
        }
    }
}

}  // namespace plana::editor
