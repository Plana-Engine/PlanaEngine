#include "Shortcuts.h"

#include <imgui.h>

#include <algorithm>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ViewMenu.h"
#include "plana/core/EnumNames.h"
#include "plana/platform/InputActionMap.h"

namespace plana::devtools {

namespace {

std::string JoinKeys(std::span<const platform::KeyCode> Keys) {
    std::string Text;
    for (const platform::KeyCode Key : Keys) {
        if (!Text.empty()) {
            Text += " / ";
        }
        Text += core::EnumName(Key);
    }
    return Text;
}

void AppendKeysRow(
    std::vector<ShortcutInfo>& Out,
    const std::string& Group,
    std::span<const platform::KeyCode> Keys,
    std::string Action
) {
    if (!Keys.empty()) {
        Out.push_back({.Group = Group, .Keys = JoinKeys(Keys), .Action = std::move(Action)});
    }
}

void AppendInputBindings(std::vector<ShortcutInfo>& Out, const platform::InputActionMap& Inputs) {
    for (const core::StringId ContextName : Inputs.ListContextNames()) {
        const platform::InputContextBindings* Bindings = Inputs.FindContext(ContextName);
        if (Bindings == nullptr) {
            continue;
        }
        const std::string Group = std::format("Input: {}", ContextName.GetText());
        if (Bindings->Move.has_value()) {
            AppendKeysRow(Out, Group, Bindings->Move->Forward, "move forward");
            AppendKeysRow(Out, Group, Bindings->Move->Backward, "move backward");
            AppendKeysRow(Out, Group, Bindings->Move->Left, "move left");
            AppendKeysRow(Out, Group, Bindings->Move->Right, "move right");
        }
        std::vector<core::StringId> ActionNames;
        ActionNames.reserve(Bindings->Actions.size());
        for (const auto& [Name, _] : Bindings->Actions) {
            ActionNames.push_back(Name);
        }
        std::ranges::sort(ActionNames, {}, &core::StringId::GetText);
        for (const core::StringId Name : ActionNames) {
            AppendKeysRow(Out, Group, Bindings->Actions.at(Name), std::string(Name.GetText()));
        }
    }
}

}  // namespace

std::string KeyChordLabel(KeyChord Chord) {
    std::string Label;
    if (Chord.Ctrl) {
        Label += "Ctrl+";
    }
    if (Chord.Shift) {
        Label += "Shift+";
    }
    if (Chord.Alt) {
        Label += "Alt+";
    }
    // ImGui names punctuation keys by word ("Slash"); show the character people look for on the keyboard.
    switch (Chord.Key) {
        case ImGuiKey_Slash:
            Label += "/";
            break;
        case ImGuiKey_Minus:
            Label += "-";
            break;
        case ImGuiKey_Equal:
            Label += "=";
            break;
        default:
            Label += ImGui::GetKeyName(Chord.Key);
            break;
    }
    return Label;
}

bool WasChordPressed(KeyChord Chord, bool Repeat) {
    const ImGuiIO& Io = ImGui::GetIO();
    if (Io.KeyCtrl != Chord.Ctrl || Io.KeyShift != Chord.Shift || Io.KeyAlt != Chord.Alt) {
        return false;
    }
    return ImGui::IsKeyPressed(Chord.Key, Repeat);
}

const DevToolsShortcut& FindShortcut(DevToolsCommand Command) {
    for (const DevToolsShortcut& Shortcut : DevToolsShortcuts) {
        if (Shortcut.Command == Command) {
            return Shortcut;
        }
    }
    // Every command has a row (test "DevTools shortcut table"); the first row keeps a missing one harmless.
    return DevToolsShortcuts.front();
}

std::string ShortcutLabel(DevToolsCommand Command) {
    return KeyChordLabel(FindShortcut(Command).Chord);
}

std::vector<ShortcutInfo> CollectShortcuts(const platform::InputActionMap& Inputs) {
    std::vector<ShortcutInfo> Rows;
    Rows.reserve(DevToolsShortcuts.size());
    for (const DevToolsShortcut& Shortcut : DevToolsShortcuts) {
        Rows.push_back(
            {.Group = "DevTools",
             .Keys = KeyChordLabel(Shortcut.Chord),
             .Action = Shortcut.Planned ? std::string(Shortcut.Action) + " (planned)" : std::string(Shortcut.Action)}
        );
    }
    AppendViewShortcuts(Rows);
    // Handled by the engine window itself (engine/platform Platform.cpp, tools/cli ScreenshotKey), not by DevTools.
    Rows.push_back({.Group = "Window", .Keys = "F12 / PrintScreen", .Action = "Screenshot to captures/ and clipboard"});
    Rows.push_back({.Group = "Window", .Keys = "F11", .Action = "Full screen on / off"});
    AppendInputBindings(Rows, Inputs);
    return Rows;
}

void DrawShortcutsWindow(bool& Open, const platform::InputActionMap& Inputs) {
    if (!Open) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2{520.0f, 560.0f}, ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Shortcuts", &Open, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    const std::vector<ShortcutInfo> Rows = CollectShortcuts(Inputs);
    std::string_view CurrentGroup;
    bool TableOpen = false;
    for (const ShortcutInfo& Row : Rows) {
        if (Row.Group != CurrentGroup) {
            if (TableOpen) {
                ImGui::EndTable();
            }
            CurrentGroup = Row.Group;
            ImGui::SeparatorText(Row.Group.c_str());
            TableOpen = ImGui::BeginTable(Row.Group.c_str(), 2, ImGuiTableFlags_RowBg);
            if (TableOpen) {
                ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, 200.0f);
                ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
            }
        }
        if (!TableOpen) {
            continue;
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(Row.Keys.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(Row.Action.c_str());
    }
    if (TableOpen) {
        ImGui::EndTable();
    }
    ImGui::End();
}

}  // namespace plana::devtools
