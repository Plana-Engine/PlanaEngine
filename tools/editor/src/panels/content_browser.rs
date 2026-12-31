//! The Content Browser page: a tile for every file of the game, and of the engine when a person asks for those.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::Arc;
use std::sync::mpsc::{Receiver, TryRecvError, channel};

use plana_asset::asset_manager::AssetManager;
use plana_core::background;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_platform::file_system::FileSystem;
use plana_ui::resources::UiRequestedAction;
use plana_world::{Reflect, Resource};

use crate::content_kind::{describe_file_name, find_content_kind};
use crate::context::EditorContext;
use crate::double_click::DoubleClick;
use crate::names::matches_search;
use crate::panel::{Panel, PanelAction};
use crate::thumbnails::{SeenContent, ThumbnailSource, Thumbnails};

const LOOK_INTERVAL_SEC: f64 = 0.5;

/// One file of the Content Browser
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorContentItem {
    /// What a drag carries, and the tooltip
    pub path: String,
    pub label: String,
    /// The picture of the file; empty shows the icon
    pub texture: String,
    /// String key of what the file is
    pub kind: StringId,
    /// String key
    pub icon: StringId,
    /// The panel style of the strip in the color of the kind
    pub kind_style: StringId,
    /// The panel style behind the label
    #[field(default = StringId::new("editor_card"))]
    pub label_style: StringId,
}

/// What the Content Browser page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorContent {
    pub tiles: Vec<EditorContentItem>,
    pub search: String,
    /// String key of the line that shows when no file is listed
    #[field(default = StringId::new("editor.field.empty"))]
    pub note: StringId,
    /// What the last click on a tile did
    pub status: String,
    pub show_engine: bool,
}

/// What a look at the content folders found.
struct FoundFiles {
    /// Those with a tile.
    paths: Vec<String>,
    pictures: Vec<ThumbnailSource>,
    has_engine_content: bool,
    seen: SeenContent,
}

const PICTURE_PIXELS: (u32, u32) = (128, 128);

pub struct ContentBrowser {
    files: Vec<String>,
    thumbnails: Thumbnails,
    /// While no look at the folders has it.
    seen: SeenContent,
    /// Whether the files are those of the engine too. `None` until they were looked up.
    lists_engine_content: Option<bool>,
    look: Option<Receiver<FoundFiles>>,
    next_look_sec: f64,
    /// Those that the search matches, in the order of the tiles.
    listed: Vec<String>,
    search: String,
    status: String,
    tile_clicks: DoubleClick,
}

impl Default for ContentBrowser {
    fn default() -> Self {
        Self {
            files: Vec::new(),
            thumbnails: Thumbnails::new(PICTURE_PIXELS),
            seen: SeenContent::default(),
            lists_engine_content: None,
            look: None,
            next_look_sec: 0.0,
            listed: Vec::new(),
            search: String::new(),
            status: String::new(),
            tile_clicks: DoubleClick::default(),
        }
    }
}

/// The game's before the engine's.
fn find_files(
    assets: &AssetManager,
    files: &FileSystem,
    has_engine_content: bool,
    mut seen: SeenContent,
) -> FoundFiles {
    let mut paths = Vec::new();
    let sources = assets.list_sources();
    for root in ["game://", "engine://"] {
        if root == "engine://" && !has_engine_content {
            continue;
        }
        let mut found = BTreeSet::from_iter(files.list_files(root, "", true));
        found.extend(
            sources
                .iter()
                .filter(|path| path.starts_with(root))
                .cloned(),
        );
        found.retain(|path| {
            let inside = &path[root.len()..];
            find_content_kind(path).is_some()
                && !inside.starts_with("cooked/")
                && !inside.starts_with("editor/")
        });
        paths.extend(found);
    }
    seen.follow_cooked_assets(assets);
    let has_picture = |path: &&String| find_content_kind(path).is_some_and(|kind| kind.has_picture);
    let pictures = paths
        .iter()
        .filter(has_picture)
        .map(|path| ThumbnailSource {
            path: path.clone(),
            other_game: None,
            content_hash: seen.hash(files, path),
        });
    FoundFiles {
        pictures: pictures.collect(),
        paths,
        has_engine_content,
        seen,
    }
}

/// Files of one name also say their folder.
fn label_files(paths: &[String]) -> Vec<String> {
    let mut counts = BTreeMap::new();
    for path in paths {
        *counts.entry(describe_file_name(path)).or_insert(0) += 1;
    }
    let labels = paths.iter().map(|path| {
        let name = describe_file_name(path);
        if counts[name] == 1 {
            return name.to_owned();
        }
        let folder = path.rsplit('/').nth(1).unwrap_or_default();
        format!("{name} ({folder})")
    });
    labels.collect()
}

impl ContentBrowser {
    fn look_for_files(&mut self, cx: &EditorContext, is_shown: bool) {
        if let Some(look) = &self.look {
            match look.try_recv() {
                Ok(found) => {
                    self.files = found.paths;
                    self.seen = found.seen;
                    self.thumbnails
                        .set_sources(cx.runtime().files(), found.pictures);
                    self.lists_engine_content = Some(found.has_engine_content);
                }
                Err(TryRecvError::Empty) => return,
                Err(TryRecvError::Disconnected) => {}
            }
            self.look = None;
        }
        let is_first = self.lists_engine_content.is_none();
        if (is_shown || is_first) && cx.desk.now_sec >= self.next_look_sec {
            self.next_look_sec = cx.desk.now_sec + LOOK_INTERVAL_SEC;
            let files = Arc::clone(cx.runtime().files());
            let assets = Arc::clone(cx.runtime().assets());
            let has_engine_content = cx.layout.engine_content_shown;
            let seen = std::mem::take(&mut self.seen);
            let (sender, receiver) = channel();
            background::spawn("editor.find_files", move || {
                // Nobody waits for it any more when the Editor stopped.
                _ = sender.send(find_files(&assets, &files, has_engine_content, seen));
            });
            self.look = Some(receiver);
        }
    }

    fn list_matches(&mut self, cx: &EditorContext) {
        let matches = |path: &&String| {
            let kind = find_content_kind(path);
            let kind = kind.map_or_else(String::new, |kind| cx.text(kind.label));
            matches_search(&format!("{path} {kind}"), &self.search)
        };
        self.listed = self.files.iter().filter(matches).cloned().collect();
    }

    /// Files that no program could render are tried once more.
    pub(crate) fn retry_thumbnails(&mut self) {
        self.thumbnails.retry_failed();
    }

    fn make_tiles(&self, cx: &mut EditorContext) -> Vec<EditorContentItem> {
        let runtime = cx.commands.runtime();
        let picked = cx.desk.picked_file.as_deref();
        let labels = label_files(&self.listed);
        let tiles = self.listed.iter().zip(labels);
        let tiles = tiles.filter_map(|(path, label)| {
            let kind = find_content_kind(path)?;
            Some(EditorContentItem {
                path: path.clone(),
                label,
                texture: self.thumbnails.show(runtime, cx.shell, path).texture,
                kind: StringId::new(kind.label),
                icon: StringId::new(kind.icon),
                kind_style: StringId::new(kind.style),
                label_style: StringId::new(if picked == Some(path) {
                    "editor_selected"
                } else {
                    "editor_card"
                }),
            })
        });
        tiles.collect()
    }

    fn describe_empty_list(&self, cx: &EditorContext) -> &'static str {
        if !self.files.is_empty() {
            "editor.content.no_match"
        } else if cx.layout.engine_content_shown {
            "editor.content.no_files"
        } else {
            "editor.content.no_game_files"
        }
    }

    fn click_tile(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let Some(path) = asked.item().and_then(|tile| self.listed.get(tile)) else {
            return;
        };
        cx.desk.picked_file = Some(path.clone());
        if !self.tile_clicks.click(path, cx.desk.now_sec) {
            return;
        }
        let kind = find_content_kind(path);
        if kind.is_some_and(|kind| kind.opens) {
            cx.open_file(path);
        } else {
            let text = if kind.is_some_and(|kind| kind.places) {
                "editor.content.drag_model"
            } else {
                "editor.content.drag_to_field"
            };
            cx.say_with(text, [("name", describe_file_name(path).into())]);
        }
        self.status.clone_from(&cx.status.text);
    }

    fn show_engine_content(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        cx.layout.engine_content_shown = asked.value == UiControlValue::Checked(true);
        self.next_look_sec = cx.desk.now_sec;
    }
}

impl Panel for ContentBrowser {
    const SCREEN: &'static str = "engine://editor/ui/panels/content_browser.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorContent;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.content_engine", Self::show_engine_content),
        ("editor.content_search", |panel, _, asked| {
            panel.search.clone_from(&asked.text);
        }),
        ("editor.content_tile", Self::click_tile),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        let is_shown = cx.shell.find_node("page_content_browser").is_some();
        self.look_for_files(cx, is_shown);
        if !is_shown {
            cx.desk.picked_file = None;
            return;
        }
        self.list_matches(cx);
        // The game gets the whole graphics card while it runs.
        let may_render = cx.runtime().is_paused();
        let listed = self.listed.iter().map(String::as_str);
        self.thumbnails.update(cx, listed, may_render);
        let shown = EditorContent {
            tiles: self.make_tiles(cx),
            search: self.search.clone(),
            note: StringId::new(if self.listed.is_empty() {
                self.describe_empty_list(cx)
            } else {
                "editor.field.empty"
            }),
            status: self.status.clone(),
            show_engine: cx.layout.engine_content_shown,
        };
        *cx.shell.view() = shown;
    }
}
