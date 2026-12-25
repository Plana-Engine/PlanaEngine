#include "DialogPanel.h"

#include <algorithm>
#include <array>
#include <utility>

#include "EditorContext.h"
#include "FieldRows.h"

namespace plana::editor {

const core::TypeDescriptor& EditorDialogResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorDialogResource>("What the modal dialog shows")
            .Field("Shown", &EditorDialogResource::Shown)
            .Field("Title", &EditorDialogResource::Title)
            .Field("Lines", &EditorDialogResource::Lines)
            .Field("ShowField", &EditorDialogResource::ShowField)
            .Field("Hint", &EditorDialogResource::Hint)
            .Field("ShowChoices", &EditorDialogResource::ShowChoices)
            .Field("Choices", &EditorDialogResource::Choices)
            .Field("ShowConfirm", &EditorDialogResource::ShowConfirm)
            .Field("Confirm", &EditorDialogResource::Confirm)
            .Field("ConfirmDisabled", &EditorDialogResource::ConfirmDisabled)
            .Field("ShowDiscard", &EditorDialogResource::ShowDiscard)
            .Field("Discard", &EditorDialogResource::Discard)
            .Field("ShowCancel", &EditorDialogResource::ShowCancel)
            .Build();
    return Descriptor;
}

ShellPanel DialogPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.dialog_confirm"_id,
        "editor.dialog_cancel"_id,
        "editor.dialog_discard"_id,
        "editor.dialog_field"_id,
        "editor.dialog_choice"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/dialog.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorDialogResource>,
        .Actions = Actions,
    };
}

void DialogPanel::EditText() {
    Editor.Shell.EditText("dialog_field", Text);
}

void DialogPanel::SetChoices(std::vector<DialogChoice> All) {
    Choices = std::move(All);
    Picked = 0;
    Text.clear();
    EditText();
}

void DialogPanel::UpdateChoices(EditorDialogResource& State) {
    Matches.clear();
    for (usize Index = 0; Index < Choices.size(); ++Index) {
        if (MatchesSearch(Choices[Index].Label, Text)) {
            Matches.push_back(Index);
        }
    }
    Picked = std::min(Picked, Matches.empty() ? 0u : Matches.size() - 1u);
    for (usize Match = 0; Match < Matches.size(); ++Match) {
        const DialogChoice& Choice = Choices[Matches[Match]];
        State.Choices.push_back(
            EditorReportItem{
                .Label = Choice.Label,
                .Value = Choice.Detail,
                .Style = Match == Picked ? "editor_selected" : "row",
            }
        );
    }
}

void DialogPanel::MovePick(const platform::InputFrame& Input) {
    if (!IsSearch()) {
        return;
    }
    const bool Up = Input.WasKeyPressed(platform::KeyCode::Up);
    if (!Up && !Input.WasKeyPressed(platform::KeyCode::Down)) {
        return;
    }
    if (Up) {
        Picked -= Picked > 0u ? 1u : 0u;
    } else if (Picked + 1u < Matches.size()) {
        ++Picked;
    }
    constexpr f32 RowPixels = 24.0f;
    const f32 Top = static_cast<f32>(Picked) * RowPixels;
    Editor.Shell.ScrollIntoView("dialog_choices", Top, Top + RowPixels);
}

void DialogPanel::RunChoice(usize Match) {
    if (Match >= Matches.size()) {
        return;
    }
    // The choice may open a dialog of its own.
    const std::function<void()> Run = Choices[Matches[Match]].Run;
    Kind = EditorDialog::None;
    Choices.clear();
    Matches.clear();
    Run();
}

}  // namespace plana::editor
