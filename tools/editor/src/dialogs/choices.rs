//! The rows or tiles of a dialog that a person searches and picks from.

use plana_core::string_id::StringId;
use plana_platform::input::{InputFrame, KeyCode};

use crate::context::EditorTask;
use crate::dialogs::{EditorDialog, EditorDialogTile};
use crate::double_click::DoubleClick;
use crate::names::{matches_search, space_words};
use crate::shell::Shell;
use crate::shell_view::EditorReportItem;
use crate::shortcuts::{ChordRepeat, KeyChord};
use crate::thumbnails::{ShownThumbnail, ThumbnailSource};

const ROWS: &str = "dialog_choices";
const TILES: &str = "dialog_tiles";
const HEADING: &str = "engine://editor/ui/dialog_heading.ui.json";
const ROW_PIXELS: f32 = 24.0;
// As in panels/dialog.ui.json and dialog_tile.ui.json, with their margins.
const TILE_COLUMNS: usize = 4;
const TILE_ROW_PIXELS: f32 = 198.0;
const HEADING_PIXELS: f32 = 32.0;

pub struct DialogTile {
    /// Tiles of a group stand together under its name.
    pub group: String,
    pub name: String,
    pub picture: ThumbnailSource,
}

pub struct DialogChoice {
    /// The path of the file, for a tile.
    pub label: String,
    /// Beside the label.
    pub detail: String,
    /// All choices of a dialog have one, or none has.
    pub tile: Option<DialogTile>,
    pub run: EditorTask,
}

struct TilePlace {
    /// Among the shown tiles and headings.
    shown_row: usize,
    top_pixels: f32,
    column: usize,
}

pub struct ChoiceList {
    all: Vec<DialogChoice>,
    /// The places in `all` of those that the search found.
    matches: Vec<usize>,
    /// In `matches`.
    picked: usize,
    /// The picked one is scrolled to once the list is laid out.
    reveals_picked: bool,
    tile_places: Vec<TilePlace>,
    tile_clicks: DoubleClick,
    up_key: ChordRepeat,
    down_key: ChordRepeat,
}

impl ChoiceList {
    pub fn new(all: Vec<DialogChoice>) -> Self {
        Self {
            matches: (0..all.len()).collect(),
            all,
            picked: 0,
            reveals_picked: true,
            tile_places: Vec::new(),
            tile_clicks: DoubleClick::default(),
            up_key: ChordRepeat::default(),
            down_key: ChordRepeat::default(),
        }
    }

    pub fn has_matches(&self) -> bool {
        !self.matches.is_empty()
    }
    fn has_tiles(&self) -> bool {
        self.all.iter().any(|choice| choice.tile.is_some())
    }
    fn found(&self) -> impl Iterator<Item = &DialogChoice> {
        self.matches.iter().map(|place| &self.all[*place])
    }
    pub(crate) fn pick_first(&mut self) {
        self.picked = 0;
        self.reveals_picked = true;
    }

    /// What is found by its label comes before what only the text beside it matches.
    pub(crate) fn search(&mut self, text: &str) {
        let (mut by_label, mut by_detail) = (Vec::new(), Vec::new());
        for (place, choice) in self.all.iter().enumerate() {
            if matches_search(&choice.label, text)
                || matches_search(&space_words(&choice.label), text)
            {
                by_label.push(place);
            } else if matches_search(&choice.detail, text) {
                by_detail.push(place);
            }
        }
        by_label.append(&mut by_detail);
        self.matches = by_label;
        self.picked = self.picked.min(self.matches.len().saturating_sub(1));
    }

    pub(crate) fn show(&mut self, view: &mut EditorDialog) {
        view.show_tiles = self.has_tiles();
        view.show_choices = !view.show_tiles;
        if view.show_tiles {
            self.show_tiles(view);
            return;
        }
        let rows = self.found().enumerate().map(|(place, choice)| {
            let is_picked = place == self.picked;
            EditorReportItem {
                label: choice.label.clone(),
                value: choice.detail.clone(),
                style: StringId::new(if is_picked { "editor_selected" } else { "row" }),
                ..EditorReportItem::default()
            }
        });
        view.choices = rows.collect();
    }

    fn show_tiles(&mut self, view: &mut EditorDialog) {
        let mut places = Vec::with_capacity(self.matches.len());
        let (mut top_pixels, mut column) = (0.0, 0);
        let mut last_group = "";
        for (place, choice) in self.found().enumerate() {
            let Some(tile) = &choice.tile else {
                continue;
            };
            let starts_group = tile.group != last_group;
            if (starts_group && column > 0) || column == TILE_COLUMNS {
                top_pixels += TILE_ROW_PIXELS;
                column = 0;
            }
            if starts_group {
                last_group = &tile.group;
                view.tiles.push(EditorDialogTile {
                    template: HEADING.to_owned(),
                    name: tile.group.clone(),
                    ..EditorDialogTile::default()
                });
                top_pixels += HEADING_PIXELS;
            }
            places.push(TilePlace {
                shown_row: view.tiles.len(),
                top_pixels,
                column,
            });
            let is_picked = place == self.picked;
            if is_picked {
                view.picked_path.clone_from(&choice.label);
            }
            view.tiles.push(EditorDialogTile {
                name: tile.name.clone(),
                path: choice.label.clone(),
                style: StringId::new(if is_picked {
                    "editor_selected"
                } else {
                    "editor_card"
                }),
                ..EditorDialogTile::default()
            });
            column += 1;
        }
        self.tile_places = places;
    }

    /// Of all tiles, also those that the search leaves out.
    pub(crate) fn pictures(&self) -> Vec<ThumbnailSource> {
        let tiles = self.all.iter().filter_map(|choice| choice.tile.as_ref());
        tiles.map(|tile| tile.picture.clone()).collect()
    }
    /// The names of the pictures that show, so that a long list renders nothing that nobody looks at.
    pub(crate) fn pictures_in_view(&self, shell: &Shell) -> Vec<String> {
        let Some(list) = shell.find_node(TILES) else {
            return Vec::new();
        };
        let top = shell.scroll_pixels(TILES);
        let bottom = top + list.size_pixels.y / shell.scale();
        let tiles = self.tile_places.iter().zip(self.found());
        let in_view = tiles.filter(|(place, _)| {
            place.top_pixels + TILE_ROW_PIXELS > top && place.top_pixels < bottom
        });
        let tiles = in_view.filter_map(|(_, choice)| choice.tile.as_ref());
        tiles.map(|tile| tile.picture.name()).collect()
    }
    pub(crate) fn show_pictures(
        &self,
        view: &mut EditorDialog,
        mut show: impl FnMut(&str) -> ShownThumbnail,
    ) {
        for (place, choice) in self.tile_places.iter().zip(self.found()) {
            if let (Some(shown), Some(tile)) = (view.tiles.get_mut(place.shown_row), &choice.tile) {
                let picture = show(&tile.picture.name());
                shown.texture = picture.texture;
                picture.mark.clone_into(&mut shown.mark);
            }
        }
    }

    pub(crate) fn reveal_picked(&mut self, shell: &mut Shell) {
        let has_tiles = self.has_tiles();
        let list = if has_tiles { TILES } else { ROWS };
        if !self.reveals_picked || !self.has_matches() || shell.find_node(list).is_none() {
            return;
        }
        self.reveals_picked = false;
        if has_tiles {
            let Some(place) = self.tile_places.get(self.picked) else {
                return;
            };
            // With the heading, which stands over the first tiles of a group.
            let top = place.top_pixels;
            shell.scroll_into_view(list, top - HEADING_PIXELS, top + TILE_ROW_PIXELS);
        } else {
            let top = self.picked as f32 * ROW_PIXELS;
            shell.scroll_into_view(list, top, top + ROW_PIXELS);
        }
    }

    /// In the nearest row that way, the last tile that is not right of the picked one.
    fn find_tile_in_next_row(&self, is_down: bool) -> usize {
        let Some(from) = self.tile_places.get(self.picked) else {
            return self.picked;
        };
        let find_row = |mut places: Box<dyn Iterator<Item = &TilePlace> + '_>| {
            let next = places.find(|place| place.top_pixels != from.top_pixels);
            next.map(|place| place.top_pixels)
        };
        let (before, after) = self.tile_places.split_at(self.picked);
        let row = if is_down {
            find_row(Box::new(after.iter()))
        } else {
            find_row(Box::new(before.iter().rev()))
        };
        let in_row = |place: &TilePlace| Some(place.top_pixels) == row;
        let nearest = self
            .tile_places
            .iter()
            .rposition(|place| in_row(place) && place.column <= from.column);
        nearest.unwrap_or(self.picked)
    }

    /// The arrow keys. Left and Right walk over tiles while no text needs them.
    pub(crate) fn move_pick(&mut self, input: &InputFrame, delta_sec: f64, is_searching: bool) {
        let mut fires = |repeat: fn(&mut Self) -> &mut ChordRepeat, key| {
            repeat(self).fires(input, KeyChord::new(key), delta_sec)
        };
        let is_up = fires(|list| &mut list.up_key, KeyCode::Up);
        let is_down = fires(|list| &mut list.down_key, KeyCode::Down);
        if !self.has_matches() {
            return;
        }
        let before = self.picked;
        let has_tiles = self.has_tiles();
        let walks = |key| has_tiles && !is_searching && input.was_key_pressed(key);
        if has_tiles && (is_up || is_down) {
            self.picked = self.find_tile_in_next_row(!is_up);
        } else if is_up || walks(KeyCode::Left) {
            self.picked = self.picked.saturating_sub(1);
        } else if is_down || walks(KeyCode::Right) {
            self.picked = (self.picked + 1).min(self.matches.len() - 1);
        }
        self.reveals_picked |= self.picked != before;
    }

    /// Picks what was clicked. Returns whether the click also runs it: a tile needs a second one.
    pub(crate) fn click(&mut self, row: usize, now_sec: f64) -> bool {
        let has_tiles = self.has_tiles();
        let clicked = if has_tiles {
            let mut places = self.tile_places.iter();
            places.position(|place| place.shown_row == row)
        } else {
            Some(row).filter(|row| *row < self.matches.len())
        };
        let Some(clicked) = clicked else {
            return false;
        };
        self.picked = clicked;
        let label = &self.all[self.matches[clicked]].label;
        !has_tiles || self.tile_clicks.click(label, now_sec)
    }

    /// The list is of no use afterwards.
    pub(super) fn take_picked(&mut self) -> Option<EditorTask> {
        let place = *self.matches.get(self.picked)?;
        self.matches.clear();
        Some(self.all.swap_remove(place).run)
    }
}
