#pragma once

#include <filesystem>

#include "EditorKeymap.h"
#include "plana/core/Result.h"

namespace plana::editor {

// One person's own Editor settings. They are kept in their application data, never in a project or its git, and
// change nothing in a game.
struct EditorPreferences {
    EditorKeymap Keys;
};

// The preferences File holds; the starting ones when there is no such file yet.
[[nodiscard]] core::Result<EditorPreferences> ReadEditorPreferences(const std::filesystem::path& File);
[[nodiscard]] core::Result<void> WriteEditorPreferences(
    const std::filesystem::path& File,
    const EditorPreferences& Preferences
);

}  // namespace plana::editor
