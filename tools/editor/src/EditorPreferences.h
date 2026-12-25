#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "EditorKeymap.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::editor {

// One person's own Editor settings. They are kept in their application data, never in a project or its git, and
// change nothing in a game.
struct EditorPreferences {
    EditorKeymap Keys;
    // The language code the Editor is shown in; empty = the system's.
    std::string Language;
    // After how many minutes without a tool call an engine that an agent session started for itself ends; nothing =
    // never. The Editor only keeps it: scripts/dev/plana_mcp.py reads the file and ends the engine.
    std::optional<u32> IdleEngineExitMinutes = 15;
};

// The preferences File holds; the starting ones when there is no such file yet.
[[nodiscard]] core::Result<EditorPreferences> ReadEditorPreferences(const std::filesystem::path& File);
[[nodiscard]] core::Result<void> WriteEditorPreferences(
    const std::filesystem::path& File,
    const EditorPreferences& Preferences
);

}  // namespace plana::editor
