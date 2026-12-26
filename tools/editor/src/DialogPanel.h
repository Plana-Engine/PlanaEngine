#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "DoubleClick.h"
#include "PanelRows.h"
#include "ShellPanel.h"
#include "Shortcuts.h"
#include "ThumbnailCache.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/InputFrame.h"
#include "plana/rhi/Device.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

// One row of the tile dialog: a heading over its group (Name) or a file's tile. Template names its row file.
struct EditorDialogTile {
    std::string Template;
    std::string Name;
    std::string Path;
    std::string Texture;
    std::string Mark;
    std::string Style = "editor_card";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorDialogResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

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
    // The same choices as tiles with pictures, and the path of the picked one.
    bool ShowTiles = false;
    std::vector<EditorDialogTile> Tiles;
    std::string PickedPath;
    bool ShowConfirm = false;
    std::string Confirm;
    bool ConfirmDisabled = false;
    // The third button, such as Don't Save.
    bool ShowDiscard = false;
    // String keys of its label and the cancel button's.
    std::string Discard = "editor.dialog.discard";
    bool ShowCancel = true;
    std::string Cancel = "editor.dialog.cancel";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class EditorDialog : u8 {
    None,
    Handoff,
    LoadScene,
    SavePath,
    Rename,
    Import,
    MakePrefab,
    MakePrefabVariant,
    NewParticleEffect,
    Recover,
    AddComponent,
    PickEntity,
    PickJoint,
    SearchCommands,
    Unsaved,
    UndoReply,
    NewChat,
    PickAgent,
    PickChatMode
};

// What a choice shows in the tile dialog; its label is the file's path.
struct DialogTile {
    std::string Group;
    std::string Name;
    ThumbnailSource Picture;
};

// A row of a search dialog: its text, the text beside it and what choosing it does.
struct DialogChoice {
    std::string Label;
    std::string Detail;
    std::function<void()> Run;
    // Only in the tile dialog.
    DialogTile Tile;
};

// The modal dialog over the Editor: which one is open, its text field and the rows of a search dialog. What each dialog
// says and does is in EditorSessionDialogs.cpp.
class DialogPanel {
public:
    explicit DialogPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.dialog_confirm"_id,
        "editor.dialog_cancel"_id,
        "editor.dialog_discard"_id,
        "editor.dialog_field"_id,
        "editor.dialog_choice"_id,
    };

    // The tiles' pictures, between the Editor's start and its shutdown.
    void StartPictures(rhi::SamplerHandle Sampler, std::string ExecutablePath);
    void StopPictures();
    void AdvanceTime(f64 FrameDeltaSec) noexcept {
        NowSec += FrameDeltaSec;
    }

    [[nodiscard]] bool IsOpen() const noexcept {
        return Kind != EditorDialog::None;
    }
    [[nodiscard]] bool IsSearch() const noexcept {
        return Kind == EditorDialog::AddComponent || Kind == EditorDialog::PickEntity ||
            Kind == EditorDialog::PickJoint || Kind == EditorDialog::SearchCommands ||
            Kind == EditorDialog::PickAgent || Kind == EditorDialog::PickChatMode || ShowsTiles();
    }
    // A search dialog whose choices are files with pictures.
    [[nodiscard]] bool ShowsTiles() const noexcept {
        return Kind == EditorDialog::LoadScene;
    }
    // Starts editing the text field with Text in it.
    void EditText();
    void SetChoices(std::vector<DialogChoice> All);
    // Shows the rows of a search dialog that match its field.
    // Finds the choices that match Text.
    void Search();
    void UpdateChoices(EditorDialogResource& State);
    // The arrow keys in a search dialog; Left and Right move over tiles while no text needs them.
    void MovePick(const platform::InputFrame& Input, f64 DeltaSec);
    void PickFirst() noexcept {
        Picked = 0;
        RevealPicked = true;
    }
    [[nodiscard]] bool HasMatches() const noexcept {
        return !Matches.empty();
    }
    [[nodiscard]] usize GetPicked() const noexcept {
        return Picked;
    }
    void RunChoice(usize Match);
    // A click on the list: a row runs at once, a tile is picked first and runs with the second quick click.
    void ClickChoice(usize Row);

    EditorDialog Kind = EditorDialog::None;
    [[nodiscard]] bool AsksForPath() const noexcept {
        return Kind == EditorDialog::SavePath || Kind == EditorDialog::MakePrefab ||
            Kind == EditorDialog::MakePrefabVariant || Kind == EditorDialog::NewParticleEffect ||
            (Kind == EditorDialog::LoadScene && !HasMatches());
    }

    // The entity a dialog is about, as it was when the dialog opened.
    core::Uuid Target;
    // What the text field holds.
    std::string Text;
    // Why the confirmed step failed; the dialog stays open to fix the path or cancel.
    std::string Error;
    // The existing file the person was asked about replacing; confirming the same path again replaces it.
    std::string ReplaceAskedFor;
    // Of a save under another name: files the open scene uses too, which it changes all the same.
    std::string SharedPrefabs;

private:
    // Where a match's tile lies: its row among the shown ones, headings included, and pixels from the list's top.
    struct TilePlace {
        usize ShownRow = 0;
        f32 TopPixels = 0.0f;
        usize Column = 0;
    };

    void ShowTiles(EditorDialogResource& State);
    void UpdatePictures(EditorDialogResource& State);
    [[nodiscard]] usize FindTileInNextRow(bool Down) const;

    EditorContext& Editor;
    // Every row, the rows (indices) that match Text, and which of those Enter chooses.
    std::vector<DialogChoice> Choices;
    std::vector<usize> Matches;
    usize Picked = 0;
    // The picked one is scrolled into view once the list is laid out.
    bool RevealPicked = false;
    ChordRepeat UpKey;
    ChordRepeat DownKey;
    std::unique_ptr<ThumbnailCache> Pictures;
    std::vector<TilePlace> TilePlaces;
    DoubleClick TileClicks;
    f64 NowSec = 0.0;
};

}  // namespace plana::editor
