#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::editor {

struct EditorContext;

struct EditorDialogResource {
    static constexpr std::string_view ResourceName = "EditorDialog";

    // The modal dialog over the Editor: title, lines (Label, Style), the path field, and the confirm button's label.
    bool Shown = false;
    std::string Title;
    std::vector<EditorReportItem> Lines;
    bool ShowField = false;
    // String key of what the empty field shows.
    std::string Hint = "editor.dialog.path_hint";
    // The rows a search dialog lists (Label, Value beside it, Style the row's panel style).
    bool ShowChoices = false;
    std::vector<EditorReportItem> Choices;
    bool ShowConfirm = false;
    std::string Confirm;
    bool ConfirmDisabled = false;
    // The third button of the unsaved changes dialog.
    bool ShowDiscard = false;
    // String key of its label.
    std::string Discard = "editor.dialog.discard";
    bool ShowCancel = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class EditorDialog : u8 {
    None,
    Handoff,
    LoadPath,
    SavePath,
    Rename,
    Import,
    MakePrefab,
    MakePrefabVariant,
    Recover,
    AddComponent,
    SearchCommands,
    Unsaved
};

// A row of a search dialog: its text, the text beside it and what choosing it does.
struct DialogChoice {
    std::string Label;
    std::string Detail;
    std::function<void()> Run;
};

// The modal dialog over the Editor: which one is open, its text field and the rows of a search dialog. What each dialog
// says and does is in EditorSessionDialogs.cpp.
class DialogPanel {
public:
    explicit DialogPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();

    [[nodiscard]] bool IsOpen() const noexcept {
        return Kind != EditorDialog::None;
    }
    [[nodiscard]] bool IsSearch() const noexcept {
        return Kind == EditorDialog::AddComponent || Kind == EditorDialog::SearchCommands;
    }
    // Starts editing the text field with Text in it.
    void EditText();
    void SetChoices(std::vector<DialogChoice> All);
    // Shows the rows of a search dialog that match its field.
    void UpdateChoices(EditorDialogResource& State);
    // Up and Down in a search dialog.
    void MovePick(const platform::InputFrame& Input);
    void PickFirst() noexcept {
        Picked = 0;
    }
    [[nodiscard]] bool HasMatches() const noexcept {
        return !Matches.empty();
    }
    [[nodiscard]] usize GetPicked() const noexcept {
        return Picked;
    }
    void RunChoice(usize Match);

    EditorDialog Kind = EditorDialog::None;
    // What the text field holds.
    std::string Text;
    // Why the confirmed step failed; the dialog stays open to fix the path or cancel.
    std::string Error;

private:
    EditorContext& Editor;
    // Every row, the rows (indices) that match Text, and which of those Enter chooses.
    std::vector<DialogChoice> Choices;
    std::vector<usize> Matches;
    usize Picked = 0;
};

}  // namespace plana::editor
