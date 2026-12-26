#pragma once

// What the pages that show entities say about them the same way.

#include <string>
#include <string_view>

#include "EditorContext.h"
#include "FieldRows.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::editor {

inline constexpr std::string_view UnsavedMark = " *";

[[nodiscard]] std::string_view FileName(std::string_view Path);
// What a person calls the entity: its name, or its index while it has none.
[[nodiscard]] std::string EntityLabel(const world::World& WorldRef, world::EntityId Entity);
[[nodiscard]] bool HasPrefabInstanceAbove(const world::World& WorldRef, world::EntityId Entity);
// What the component held before anyone changed it: its prefab's values, or its defaults outside of a prefab instance.
[[nodiscard]] core::Json ReadStartValues(
    const world::World& WorldRef,
    world::EntityId Entity,
    const world::IComponentPool& Pool
);
// Marks the rows (from First on) of fields whose change is not saved yet, and says who made it.
void MarkUnsavedFields(const EditorContext& Editor, FieldRows& Rows, usize First);
// The same for the rows of one tuning. Unsaved: its changed fields.
void MarkUnsavedTuningFields(
    const EditorContext& Editor,
    FieldRows& Rows,
    usize First,
    const world::TuningSlot& Slot,
    const core::Json& Unsaved
);

}  // namespace plana::editor
