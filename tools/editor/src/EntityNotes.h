#pragma once

#include <string>
#include <vector>

#include "plana/world/World.h"

namespace plana::editor {

struct EditorContext;

// Why the entity does not look or act as its fields say: another one is used in its place, a file is missing, or two
// values rule each other out. Details shows these above the fields.
[[nodiscard]] std::vector<std::string> ListEntityNotes(const EditorContext& Editor, world::EntityId Entity);

}  // namespace plana::editor
