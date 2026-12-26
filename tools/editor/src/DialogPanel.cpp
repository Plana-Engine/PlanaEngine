#include "DialogPanel.h"

#include <algorithm>
#include <array>
#include <utility>

#include "EditorContext.h"
#include "FieldRows.h"

namespace plana::editor {

const core::TypeDescriptor& EditorDialogTile::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorDialogTile>("One tile, or the heading of a group of them, in the modal dialog")
            .Field("Template", &EditorDialogTile::Template)
            .Field("Name", &EditorDialogTile::Name)
            .Field("Path", &EditorDialogTile::Path)
            .Field("Texture", &EditorDialogTile::Texture)
            .Field("Mark", &EditorDialogTile::Mark)
            .Field("Style", &EditorDialogTile::Style)
            .Build();
    return Descriptor;
}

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
            .Field("ShowTiles", &EditorDialogResource::ShowTiles)
            .Field("Tiles", &EditorDialogResource::Tiles)
            .Field("PickedPath", &EditorDialogResource::PickedPath)
            .Field("ShowConfirm", &EditorDialogResource::ShowConfirm)
            .Field("Confirm", &EditorDialogResource::Confirm)
            .Field("ConfirmDisabled", &EditorDialogResource::ConfirmDisabled)
            .Field("ShowDiscard", &EditorDialogResource::ShowDiscard)
            .Field("Discard", &EditorDialogResource::Discard)
            .Field("ShowCancel", &EditorDialogResource::ShowCancel)
            .Field("Cancel", &EditorDialogResource::Cancel)
            .Build();
    return Descriptor;
}

namespace {

constexpr f32 RowPixels = 24.0f;
// As in panels/dialog.ui.json and dialog_tile.ui.json, with their margins.
constexpr usize TileColumns = 4;
constexpr f32 TileRowPixels = 198.0f;
constexpr f32 HeadingPixels = 32.0f;
constexpr f32 TileListPixels = 440.0f;
constexpr std::string_view HeadingFile = "engine://editor/ui/dialog_heading.ui.json";
// Twice the width a tile shows it at, for a sharp picture.
constexpr ThumbnailSize PictureSize{.WidthPixels = 416, .HeightPixels = 234};

}  // namespace

ShellPanel DialogPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/dialog.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorDialogResource>,
    };
}

void DialogPanel::StartPictures(rhi::SamplerHandle Sampler, std::string ExecutablePath) {
    Pictures = std::make_unique<ThumbnailCache>(*Editor.RuntimePtr, Sampler, std::move(ExecutablePath), PictureSize);
}

void DialogPanel::StopPictures() {
    Pictures.reset();
}

void DialogPanel::EditText() {
    Editor.Shell.EditText("dialog_field", Text);
}

void DialogPanel::SetChoices(std::vector<DialogChoice> All) {
    Choices = std::move(All);
    if (ShowsTiles()) {
        std::vector<std::string> Names;
        Names.reserve(Choices.size());
        for (const DialogChoice& Choice : Choices) {
            Names.push_back(Choice.Tile.Picture.Name);
            Pictures->SetSource(Choice.Tile.Picture);
        }
        Pictures->KeepOnly(Names);
    }
    PickFirst();
    Text.clear();
    EditText();
}

void DialogPanel::Search() {
    Matches.clear();
    std::vector<usize> OnlyDescribed;
    for (usize Index = 0; Index < Choices.size(); ++Index) {
        const DialogChoice& Choice = Choices[Index];
        if (MatchesSearch(Choice.Label, Text) || MatchesSearch(SpaceWords(Choice.Label), Text)) {
            Matches.push_back(Index);
        } else if (MatchesSearch(Choice.Detail, Text)) {
            OnlyDescribed.push_back(Index);
        }
    }
    Matches.insert(Matches.end(), OnlyDescribed.begin(), OnlyDescribed.end());
    Picked = std::min(Picked, Matches.empty() ? 0u : Matches.size() - 1u);
}

void DialogPanel::UpdateChoices(EditorDialogResource& State) {
    Search();
    if (ShowsTiles()) {
        ShowTiles(State);
        UpdatePictures(State);
        return;
    }
    if (RevealPicked && Editor.Shell.FindNode("dialog_choices").has_value()) {
        const f32 Top = static_cast<f32>(Picked) * RowPixels;
        Editor.Shell.ScrollIntoView("dialog_choices", Top, Top + RowPixels);
        RevealPicked = false;
    }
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

void DialogPanel::ShowTiles(EditorDialogResource& State) {
    TilePlaces.clear();
    f32 Top = 0.0f;
    usize Column = 0;
    std::string_view Group;
    for (usize Match = 0; Match < Matches.size(); ++Match) {
        const DialogChoice& Choice = Choices[Matches[Match]];
        const DialogTile& Tile = Choice.Tile;
        const bool NewGroup = Tile.Group != Group;
        if ((NewGroup && Column > 0u) || Column == TileColumns) {
            Top += TileRowPixels;
            Column = 0;
        }
        if (NewGroup) {
            Group = Tile.Group;
            State.Tiles.push_back(EditorDialogTile{.Template = std::string(HeadingFile), .Name = Tile.Group});
            Top += HeadingPixels;
        }
        TilePlaces.push_back(TilePlace{.ShownRow = State.Tiles.size(), .TopPixels = Top, .Column = Column});
        State.Tiles.push_back(
            EditorDialogTile{
                .Name = Tile.Name,
                .Path = Choice.Label,
                .Style = Match == Picked ? "editor_selected" : "editor_card",
            }
        );
        ++Column;
    }
    State.PickedPath = Matches.empty() ? std::string() : Choices[Matches[Picked]].Label;
    if (RevealPicked && !TilePlaces.empty() && Editor.Shell.FindNode("dialog_tiles").has_value()) {
        const f32 PickedTop = TilePlaces[Picked].TopPixels;
        // With the heading, which stands over the first tiles of a group.
        Editor.Shell.ScrollIntoView("dialog_tiles", PickedTop - HeadingPixels, PickedTop + TileRowPixels);
        RevealPicked = false;
    }
}

// Only the tiles in view get pictures, so a long list renders nothing nobody looks at.
void DialogPanel::UpdatePictures(EditorDialogResource& State) {
    const f32 ViewTop = Editor.Shell.GetScrollPixels("dialog_tiles");
    std::vector<std::string> InView;
    for (usize Match = 0; Match < Matches.size(); ++Match) {
        const f32 Top = TilePlaces[Match].TopPixels;
        if (Top + TileRowPixels > ViewTop && Top < ViewTop + TileListPixels) {
            InView.push_back(Choices[Matches[Match]].Tile.Picture.Name);
        }
    }
    Pictures->Update(InView);
    for (usize Match = 0; Match < Matches.size(); ++Match) {
        ShownThumbnail Shown = Pictures->Show(Choices[Matches[Match]].Tile.Picture.Name, Editor.Shell);
        EditorDialogTile& Tile = State.Tiles[TilePlaces[Match].ShownRow];
        Tile.Texture = std::move(Shown.Texture);
        Tile.Mark = std::move(Shown.Mark);
    }
}

usize DialogPanel::FindTileInNextRow(bool Down) const {
    const TilePlace From = TilePlaces[Picked];
    // The nearest row that way, and in it the last tile that is not right of this one.
    usize Found = Picked;
    for (usize Step = 1; Down ? Picked + Step < TilePlaces.size() : Step <= Picked; ++Step) {
        const usize Match = Down ? Picked + Step : Picked - Step;
        const TilePlace& Place = TilePlaces[Match];
        if (Place.TopPixels == From.TopPixels) {
            continue;
        }
        if (Found != Picked && Place.TopPixels != TilePlaces[Found].TopPixels) {
            break;
        }
        if (Found == Picked || (Down ? Place.Column <= From.Column : TilePlaces[Found].Column > From.Column)) {
            Found = Match;
        }
    }
    return Found;
}

void DialogPanel::MovePick(const platform::InputFrame& Input, f64 DeltaSec) {
    if (!IsSearch() || Matches.empty()) {
        return;
    }
    const usize Before = Picked;
    const bool Tiles = ShowsTiles();
    const bool Up = UpKey.Fires(Input, KeyChord{.Key = platform::KeyCode::Up}, DeltaSec);
    const bool Down = DownKey.Fires(Input, KeyChord{.Key = platform::KeyCode::Down}, DeltaSec);
    if (Tiles && (Up || Down)) {
        Picked = FindTileInNextRow(!Up);
    } else if (Up || (Tiles && Text.empty() && Input.WasKeyPressed(platform::KeyCode::Left))) {
        Picked -= Picked > 0u ? 1u : 0u;
    } else if (Down || (Tiles && Text.empty() && Input.WasKeyPressed(platform::KeyCode::Right))) {
        Picked = std::min(Picked + 1u, Matches.size() - 1u);
    }
    RevealPicked = RevealPicked || Picked != Before;
}

void DialogPanel::ClickChoice(usize Row) {
    if (!ShowsTiles()) {
        RunChoice(Row);
        return;
    }
    const auto Clicked = std::ranges::find(TilePlaces, Row, &TilePlace::ShownRow);
    if (Clicked == TilePlaces.end()) {
        return;
    }
    Picked = static_cast<usize>(Clicked - TilePlaces.begin());
    if (TileClicks.Click(Choices[Matches[Picked]].Label, NowSec)) {
        RunChoice(Picked);
    }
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
