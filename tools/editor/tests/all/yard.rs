//! The Editor on a game folder of its own, with what a person does to it.

use std::fs;
use std::path::{Path, PathBuf};

use plana_agent::{EditSource, EditorCommands};
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::error::Result;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::{self, History};
use plana_core::math::{Vec2, WorldPosition};
use plana_core::scene_files::write_scene;
use plana_core::uuid::Uuid;
use plana_editor::dialogs::EditorDialog;
use plana_editor::fields::EditorFieldItem;
use plana_editor::panels::{EditorDetails, EditorEnvironmentMixer, EditorProjectSettings};
use plana_editor::play::PlayState;
use plana_editor::viewport_view::ViewportView;
use plana_editor::{EditorOptions, RunningEditor};
use plana_gameplay::game::Game;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::platform::{PlatformConfig, PlatformMode, WindowDescription};
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_ui::components::NodeArea;
use plana_world::components::{ChildOf, GlobalTransform, Name, Transform};
use plana_world::entity::EntityId;
use plana_world::world::World;
use tempfile::TempDir;

pub const POST: &str = "018f3a10-0000-4000-8000-0000000000e1";
pub const FIRST_LAMP: &str = "018f3a10-0000-4000-8000-0000000000e2";
pub const SECOND_LAMP: &str = "018f3a10-0000-4000-8000-0000000000e3";
pub const YARD: &str = "game://scenes/yard.scene.json";
pub const TOON_KIT: &str = "engine://models/toon_test_kit/toon_test_kit.gltf";
pub const LAMP: &str = "game://prefabs/lamp.prefab.json";

pub fn entity(uuid: &str, name: &str, components: Json) -> Json {
    json_object! { "uuid": uuid, "name": name, "components": components }
}
pub fn place(x: f64, y: f64, z: f64) -> Json {
    json_object! { "position": Json::Array(vec![x.into(), y.into(), z.into()]) }
}
pub fn scene(entities: Vec<Json>) -> Json {
    json_object! { "schema_version": 5, "scene_name": "yard", "entities": Json::Array(entities) }
}
fn lamp_prefab() -> Json {
    const ROOT: &str = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
    let root = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
    };
    let bulb = json_object! {
        "Transform": place(0.0, 1.0, 0.0),
        "ChildOf": json_object! { "parent": ROOT },
    };
    let bulb = entity("8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c", "Bulb", bulb);
    json_object! {
        "schema_version": 5,
        "entities": Json::Array(vec![entity(ROOT, "Lamp", root), bulb]),
    }
}
/// A post, and two instances of a lamp prefab, whose root has a bulb under it.
pub fn yard() -> Json {
    let lamp = |uuid, x| {
        let components = json_object! {
            "Transform": place(x, 0.0, 0.0),
            "Prefab": json_object! { "path": LAMP },
        };
        entity(uuid, "Lamp", components)
    };
    let post = json_object! { "Transform": Json::object() };
    let entities = [
        entity(POST, "Post", post),
        lamp(FIRST_LAMP, 2.0),
        lamp(SECOND_LAMP, 4.0),
    ];
    scene(entities.into())
}

fn copy_folder(from: &Path, to: &Path) {
    fs::create_dir_all(to).unwrap();
    for entry in fs::read_dir(from).unwrap() {
        let entry = entry.unwrap();
        let copy = to.join(entry.file_name());
        if entry.file_type().unwrap().is_dir() {
            copy_folder(&entry.path(), &copy);
        } else {
            fs::copy(entry.path(), copy).unwrap();
        }
    }
}

pub struct Yard {
    pub commands: EditorCommands,
    pub editor: RunningEditor,
    pub folder: TempDir,
}

fn make_folder(files: &[(&str, &Json)]) -> TempDir {
    let folder = tempfile::tempdir().expect("a temporary folder");
    let lamp = lamp_prefab();
    let mut game = FileSystem::default();
    game.mount_folder("game", &folder.path().join("game"), 0, Access::ReadWrite);
    for (path, content) in files.iter().copied().chain([(LAMP, &lamp)]) {
        if path.ends_with(SCENE_SUFFIX) {
            write_scene(&game, path, content).unwrap();
            continue;
        }
        let file = folder
            .path()
            .join("game")
            .join(path.trim_start_matches("game://"));
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        fs::write(file, content.to_canonical_text()).unwrap();
    }
    folder
}

impl Yard {
    pub fn new() -> Self {
        Self::with_scene(&yard())
    }
    pub fn with_scene(scene: &Json) -> Self {
        Self::with_files(&[(YARD, scene)], |_| {})
    }
    /// `change` gets the folder of the yard.
    pub fn with_options(change: impl FnOnce(&Path, &mut EditorOptions)) -> Self {
        Self::start(make_folder(&[(YARD, &yard())]), |_| {}, change)
    }
    /// One of the files has to be the scene `YARD`.
    pub fn with_files(files: &[(&str, &Json)], change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        Self::start(make_folder(files), change, |_, _| {})
    }
    /// One of the files has to be the scene `YARD`.
    pub fn with_game(files: &[(&str, &Json)], game: Box<dyn Game>) -> Self {
        Self::start_game(make_folder(files), Some(game), |_| {}, |_, _| {})
    }

    /// `None` on a machine that cannot draw.
    pub fn drawing() -> Option<Self> {
        if !can_tests_draw() {
            return None;
        }
        let folder = make_folder(&[(YARD, &yard())]);
        let target = Path::new(env!("CARGO_TARGET_TMPDIR"));
        let draws = |config: &mut RuntimeConfig| {
            config.files.executable_folder = target.with_file_name("debug");
            config.graphics.mode = GraphicsMode::Required;
            config.graphics.validation = true;
            config.graphics.cache_folder = Some(target.join("graphics_cache"));
        };
        Some(Self::start(folder, draws, |_, _| {}))
    }

    /// With engine files of its own, among them the cooked model `TOON_KIT`, so that a save may change them.
    pub fn with_toon_kit(scene: &Json) -> Self {
        const PARTS: [&str; 5] = [
            "editor",
            "fonts",
            "localization",
            "ui",
            "models/toon_test_kit",
        ];
        let own_files = |config: &mut RuntimeConfig| {
            let engine = config.files.content_root.take().unwrap();
            let game = config.files.game_content_root.as_ref().unwrap();
            let own = game.with_file_name("engine");
            for part in PARTS {
                copy_folder(&engine.join(part), &own.join(part));
            }
            let options = GltfCookOptions {
                key: Some(TOON_KIT.to_owned()),
                ..GltfCookOptions::default()
            };
            let model = own.join(TOON_KIT.trim_start_matches("engine://"));
            cook_gltf_file(&model, &own.join("cooked"), &options).expect("the model cooks");
            config.files.content_root = Some(own);
        };
        Self::with_files(&[(YARD, scene)], own_files)
    }

    fn start(
        folder: TempDir,
        change: impl FnOnce(&mut RuntimeConfig),
        change_options: impl FnOnce(&Path, &mut EditorOptions),
    ) -> Self {
        Self::start_game(folder, None, change, change_options)
    }
    fn start_game(
        folder: TempDir,
        game: Option<Box<dyn Game>>,
        change: impl FnOnce(&mut RuntimeConfig),
        change_options: impl FnOnce(&Path, &mut EditorOptions),
    ) -> Self {
        logging::start();
        logging::set_console(false);
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                window: WindowDescription {
                    width: 1280,
                    height: 720,
                    ..WindowDescription::default()
                },
            },
            ..RuntimeConfig::default()
        };
        let engine_content = concat!(env!("CARGO_MANIFEST_DIR"), "/../../engine/content");
        config.files.content_root = Some(engine_content.into());
        config.files.game_content_root = Some(folder.path().join("game"));
        config.files.save_folder = Some(folder.path().join("save"));
        config.files.capture_folder = Some(folder.path().join("capture"));
        change(&mut config);
        let history = History::new(History::DEFAULT_CAPACITY);
        let mut runtime = Runtime::new(config, game).expect("the engine starts");
        runtime.set_paused(true);
        runtime.load_scene(YARD).expect("the yard opens");
        let mut commands = EditorCommands::new(runtime, history);
        let mut options = EditorOptions {
            starts_paused: true,
            preferences_file: Some(folder.path().join("editor_preferences.json")),
            ..EditorOptions::default()
        };
        change_options(folder.path(), &mut options);
        let editor = RunningEditor::start(&mut commands, options).expect("the Editor starts");
        let mut yard = Self {
            commands,
            editor,
            folder,
        };
        yard.step(2);
        yard
    }
    /// The next start of the Editor on the same files.
    pub fn reopen(self) -> Self {
        self.reopen_after(|| {})
    }
    pub fn reopen_after(self, change_files: impl FnOnce()) -> Self {
        let folder = self.close();
        change_files();
        Self::start(folder, |_| {}, |_, _| {})
    }
    pub fn reopen_with(self, change_options: impl FnOnce(&Path, &mut EditorOptions)) -> Self {
        Self::start(self.close(), |_| {}, change_options)
    }
    fn close(mut self) -> TempDir {
        self.editor.stop(&mut self.commands);
        self.folder
    }

    pub fn file(&self, path: &str) -> PathBuf {
        let game = self.folder.path().join("game");
        game.join(path.trim_start_matches("game://"))
    }
    pub fn preferences_file(&self) -> PathBuf {
        self.folder.path().join("editor_preferences.json")
    }

    pub fn step(&mut self, frames: u32) {
        for _ in 0..frames {
            self.commands.step_frame().expect("the frame runs");
        }
    }
    pub fn point(&mut self, at: Vec2, down: bool, changed: bool, held: &[KeyCode]) {
        let mut frame = InputFrame {
            pointer_position: Some(at),
            ..InputFrame::default()
        };
        frame.keys.down = held.iter().copied().collect();
        frame.keys.down.set(KeyCode::MouseLeft, down);
        if changed {
            frame.keys.record(KeyCode::MouseLeft, down);
        }
        self.commands.runtime_mut().platform().inject_input(frame);
        self.step(1);
    }
    pub fn click_at(&mut self, at: Vec2, held: &[KeyCode]) {
        self.point(at, true, true, held);
        self.point(at, false, true, held);
        self.step(1);
    }
    pub fn click(&mut self, node: &str) {
        self.click_at(self.middle_of(node), &[]);
    }
    pub fn right_click_at(&mut self, at: Vec2) {
        for down in [true, false] {
            let mut frame = InputFrame {
                pointer_position: Some(at),
                ..InputFrame::default()
            };
            frame.keys.down.set(KeyCode::MouseRight, down);
            frame.keys.record(KeyCode::MouseRight, down);
            self.commands.runtime_mut().platform().inject_input(frame);
            self.step(1);
        }
    }
    pub fn drag(&mut self, from: Vec2, to: Vec2) {
        self.point(from, true, true, &[]);
        self.point(from + Vec2::new(0.0, 12.0), true, false, &[]);
        self.point(to, true, false, &[]);
        self.point(to, false, true, &[]);
        self.step(2);
    }
    pub fn turn_wheel(&mut self, at: Vec2, steps: f32) {
        self.commands
            .runtime_mut()
            .platform()
            .inject_input(InputFrame {
                pointer_position: Some(at),
                scroll_delta: steps,
                ..InputFrame::default()
            });
        self.step(2);
    }
    pub fn press(&mut self, key: KeyCode, held: &[KeyCode]) {
        for down in [true, false] {
            let mut frame = InputFrame::default();
            if down {
                frame.keys.down = held.iter().copied().collect();
            }
            frame.keys.down.set(key, down);
            frame.keys.record(key, down);
            self.commands.runtime_mut().platform().inject_input(frame);
            self.step(1);
        }
        self.step(1);
    }
    pub fn type_text(&mut self, text: &str) {
        self.commands
            .runtime_mut()
            .platform()
            .inject_text_input(text);
        self.step(2);
    }
    /// Enter in the text field being typed in.
    pub fn submit(&mut self) {
        let platform = self.commands.runtime_mut().platform();
        platform.inject_text_edit_key(KeyCode::Enter, false);
        self.step(2);
    }

    /// Runs what the search in all commands finds first.
    pub fn run_by_name(&mut self, name: &str) {
        self.press(KeyCode::KeyP, &[KeyCode::LeftControl]);
        self.type_text(name);
        self.submit();
        self.step(2);
    }
    /// Replaces what the field of the dialog holds and confirms it.
    pub fn answer(&mut self, text: &str) {
        let editor = self.editor.borrow();
        let shown = editor.shell().field_text("dialog_field").chars().count();
        drop(editor);
        for _ in 0..shown {
            let platform = self.commands.runtime_mut().platform();
            platform.inject_text_edit_key(KeyCode::Backspace, false);
        }
        self.step(1);
        self.type_text(text);
        self.click("dialog_confirm");
        self.step(1);
    }
    pub fn dialog(&self) -> EditorDialog {
        let editor = self.editor.borrow();
        let dialog = editor.shell().views().resource::<EditorDialog>();
        dialog.expect("the dialog has a view").clone()
    }
    pub fn close_window(&mut self) {
        let close = InputFrame {
            quit_requested: true,
            ..InputFrame::default()
        };
        self.commands.runtime_mut().platform().inject_input(close);
        self.step(2);
    }
    pub fn is_closed(&mut self) -> bool {
        self.commands.runtime_mut().platform().should_quit()
    }

    pub fn shows(&self, node: &str) -> bool {
        self.editor.borrow().shell().find_node(node).is_some()
    }
    #[track_caller]
    pub fn node(&self, node: &str) -> NodeArea {
        let found = self.editor.borrow().shell().find_node(node);
        found.unwrap_or_else(|| panic!("'{node}' does not show"))
    }
    #[track_caller]
    pub fn middle_of(&self, node: &str) -> Vec2 {
        let area = self.node(node);
        area.min_pixels + area.size_pixels * 0.5
    }
    pub fn outliner_row(&self, row: u32) -> Vec2 {
        let rows = self.node("outliner_rows");
        rows.min_pixels + Vec2::new(90.0, 22.0 * row as f32 + 11.0)
    }

    pub fn details(&self) -> EditorDetails {
        let editor = self.editor.borrow();
        let details = editor.shell().views().resource::<EditorDetails>();
        details.expect("the Details page has a view").clone()
    }
    /// The rows of any list of fields.
    fn field_rows(&self, list: &str) -> Vec<EditorFieldItem> {
        let editor = self.editor.borrow();
        let views = editor.shell().views();
        let rows = match list {
            "inspector_rows" => views.resource::<EditorDetails>().map(|view| &view.rows),
            "env_mixer_rows" => views
                .resource()
                .map(|view: &EditorEnvironmentMixer| &view.rows),
            "project_settings_rows" => views
                .resource()
                .map(|view: &EditorProjectSettings| &view.rows),
            _ => None,
        };
        rows.expect("the list has a view").clone()
    }
    #[track_caller]
    fn place_of_row(&self, list: &str, label: &str) -> usize {
        let rows = self.field_rows(list);
        // A field with an unsaved change has a mark after its name.
        let name = |row: &EditorFieldItem| row.label.split(" *").next() == Some(label);
        let place = rows.iter().position(|row| row.label == label || name(row));
        let labels = || {
            rows.iter()
                .map(|row| row.label.as_str())
                .collect::<Vec<_>>()
        };
        place.unwrap_or_else(|| panic!("no row '{label}' in {:?}", labels()))
    }
    pub fn labels_in(&self, list: &str) -> Vec<String> {
        let rows = self.field_rows(list).into_iter();
        rows.map(|row| row.label).collect()
    }
    #[track_caller]
    pub fn row_in(&self, list: &str, label: &str) -> EditorFieldItem {
        let place = self.place_of_row(list, label);
        self.field_rows(list).swap_remove(place)
    }
    /// A place in the row, by its part of the row's width.
    #[track_caller]
    pub fn place_in(&self, list: &str, label: &str, part: f32) -> Vec2 {
        let y = 24.0 * self.place_of_row(list, label) as f32 + 12.0;
        let scrolled = self.editor.borrow().shell().scroll_pixels(list);
        let list = self.node(list);
        list.min_pixels + Vec2::new(list.size_pixels.x * part, y - scrolled)
    }
    #[track_caller]
    pub fn row(&self, label: &str) -> EditorFieldItem {
        self.row_in("inspector_rows", label)
    }
    /// In the row of Details.
    #[track_caller]
    pub fn in_row(&self, label: &str, part: f32) -> Vec2 {
        self.place_in("inspector_rows", label, part)
    }
    /// Replaces what was searched before.
    pub fn search_details(&mut self, text: &str) {
        self.click("details_search");
        for _ in 0..self.details().search.len() {
            let platform = self.commands.runtime_mut().platform();
            platform.inject_text_edit_key(KeyCode::Backspace, false);
        }
        self.type_text(text);
    }
    /// Replaces the text of the field at `at` and ends the typing.
    pub fn retype(&mut self, at: Vec2, text: &str) {
        self.click_at(at, &[]);
        self.type_text(text);
        self.submit();
    }

    /// The 3D view as the person sees it.
    #[track_caller]
    pub fn view(&self) -> ViewportView {
        let image = self.node("viewport_image");
        let camera = self.commands.runtime().view_camera();
        ViewportView {
            camera: camera.expect("the view has a camera"),
            min_pixels: image.min_pixels,
            size_pixels: image.size_pixels,
        }
    }
    #[track_caller]
    pub fn pixels_of(&self, place: WorldPosition) -> Vec2 {
        let pixels = self.view().to_pixels(place);
        pixels.expect("the place is in front of the camera")
    }
    pub fn place_of(&self, uuid: &str) -> WorldPosition {
        let place = self.world().get::<GlobalTransform>(self.find(uuid));
        place.expect("the entity has a place").position
    }

    pub fn world(&self) -> &World {
        &self.commands.runtime().world
    }
    #[track_caller]
    pub fn find(&self, uuid: &str) -> EntityId {
        let found = self
            .world()
            .entities()
            .find_by_uuid(Uuid::parse(uuid).unwrap());
        found.unwrap_or_else(|| panic!("no entity {uuid}"))
    }
    pub fn x_of(&self, uuid: &str) -> f64 {
        let transform = self.world().get::<Transform>(self.find(uuid));
        transform.unwrap().position.x
    }
    pub fn parent_of(&self, uuid: &str) -> Option<String> {
        let child_of = self.world().get::<ChildOf>(self.find(uuid))?;
        Some(child_of.parent.unwrap().id.to_string())
    }
    pub fn count_entities(&self) -> usize {
        self.world().query::<&Name>().into_iter().count()
    }
    pub fn selected(&self) -> Vec<String> {
        let editor = self.editor.borrow();
        let selected = editor.selection().all().iter();
        let uuid = |entity| self.world().entities().uuid(entity).unwrap().to_string();
        selected.map(|entity| uuid(*entity)).collect()
    }
    pub fn select(&mut self, uuids: &[&str]) {
        let entities: Vec<_> = uuids.iter().map(|uuid| self.find(uuid)).collect();
        let mut editor = self.editor.borrow_mut();
        editor.act(&mut self.commands, |cx, _| {
            cx.selection.clear();
            for entity in entities {
                cx.selection.add(entity);
            }
        });
        drop(editor);
        self.step(1);
    }
    pub fn play_state(&self) -> PlayState {
        PlayState::of(self.commands.runtime())
    }
    pub fn status(&self) -> String {
        self.editor.borrow().status().text.clone()
    }

    #[track_caller]
    pub fn run(&mut self, command: &str, params: Json) -> Json {
        let answer = self.commands.invoke(command, &params, &EditSource::Person);
        answer.unwrap_or_else(|error| panic!("{command}: {error}"))
    }
    pub fn run_as_ai(&mut self, command: &str, params: Json) -> Result<Json> {
        let answer = self
            .commands
            .invoke(command, &params, &EditSource::agent("chat"));
        self.step(2);
        answer
    }
    pub fn open(&mut self, path: &str) {
        self.run("scene_load", json_object! { "path": path });
        self.step(2);
    }
    pub fn undo(&mut self) {
        self.run("edit_undo", Json::object());
    }
}
