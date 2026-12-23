#pragma once

// The Project Settings rows of the two input tunings, whose values are maps and lists: one row per action, move
// direction and axis with its keys as words, and one row per key with its prompt image. Their edits are tuning_patch
// calls like every other row's (FieldRowSource::Path).

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "plana/core/Json.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/InputPrompt.h"

namespace plana::editor {

// "W", "Left Shift", "Gamepad South".
[[nodiscard]] std::string KeyText(platform::KeyCode Key);
[[nodiscard]] std::string KeyListText(const platform::InputKeyList& Keys);
// The key names in a comma-separated text, as JSON for a key list. A word that is no key stays as typed, so the
// tuning refuses it and says why.
[[nodiscard]] core::Json ReadKeyListText(std::string_view Text);

// AddingKeyTo is the path of the row that waits for a key press.
void AddInputBindingRows(
    FieldRows& Rows,
    const platform::InputBindingsParams& Bindings,
    const FieldSections& Sections,
    const std::optional<std::vector<std::string>>& AddingKeyTo
);
void AddInputPromptRows(FieldRows& Rows, const platform::InputPromptParams& Prompts, const FieldSections& Sections);

}  // namespace plana::editor
