#pragma once

// The Project Settings rows of the two input tunings, whose values are maps and lists: one row per action, move
// direction and axis with its keys as words, one text field for the keyboard and mouse and one for the gamepad, and one
// row per key with its prompt image. Their edits are tuning_patch calls like every other row's (FieldRowSource::Path).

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

class EditorShell;

// "W", "Left Shift", "Gamepad South".
[[nodiscard]] std::string KeyText(platform::KeyCode Key);
[[nodiscard]] std::string KeyListText(const platform::InputKeyList& Keys);
// The key names in a comma-separated text, as JSON for a key list. A word that is no key stays as typed, so the
// tuning refuses it and says why.
[[nodiscard]] core::Json ReadKeyListText(std::string_view Text);
// The words of a typed key list that are no key.
[[nodiscard]] std::string ListUnknownKeys(std::string_view Text);
// The typed key list without them.
[[nodiscard]] std::string KeepKnownKeys(std::string_view Text);

// The key list Current with the keys of one device replaced by the typed ones. The JSON keeps one list: a key's name
// already says its device, so a gamepad button typed in the keyboard field shows in the gamepad field.
[[nodiscard]] core::Json ReplaceDeviceKeys(
    const core::Json& Current,
    platform::InputDeviceKind Device,
    std::string_view Text
);

// AddingKeyTo is the path of the row that waits for a key press.
// What else in the same input context the key Name works, as "jump, move/forward"; Path: the key list it was given to.
[[nodiscard]] std::string ListKeyUses(
    const core::Json& Bindings,
    const std::vector<std::string>& Path,
    const core::Json& Name
);

void AddInputBindingRows(
    FieldRows& Rows,
    const platform::InputBindingsParams& Bindings,
    const FieldSections& Sections,
    const std::optional<std::vector<std::string>>& AddingKeyTo,
    const EditorShell& Shell
);
void AddInputPromptRows(
    FieldRows& Rows,
    const platform::InputPromptParams& Prompts,
    const FieldSections& Sections,
    const EditorShell& Shell
);

}  // namespace plana::editor
