//! A game folder with a yard that a person and an agent edit, on an engine without a window.

use std::path::{Path, PathBuf};

use plana_agent::{EditSource, EditorCommands};
use plana_core::asset_path::{SCENE_SUFFIX, ScenePath};
use plana_core::json::Json;
use plana_core::logging::{self, History};
use plana_core::reflect::FieldFilter;
use plana_core::scene_files::{read_scene, write_scene};
use plana_core::uuid::Uuid;
use plana_gameplay::game::Game;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::{FrameEnd, Runtime};
use plana_world::components::{ChildOf, Name, Transform};
use plana_world::entity::EntityId;
use plana_world::world::World;
use serde_json::{Value, json};
use tempfile::TempDir;

pub const YARD: &str = "game://scenes/yard.scene.json";
pub const LAMP: &str = "game://prefabs/lamp.prefab.json";
pub const POST: &str = "018f3a10-0000-4000-8000-0000000000e1";
pub const FIRST_LAMP: &str = "018f3a10-0000-4000-8000-0000000000e2";
pub const SECOND_LAMP: &str = "018f3a10-0000-4000-8000-0000000000e3";
pub const MOVER: &str = "018f3a10-0000-4000-8000-0000000000c1";
/// For what a test spawns.
pub const FENCE: &str = "018f3a10-0000-4000-8000-0000000000d3";
pub const SIGN: &str = "018f3a10-0000-4000-8000-0000000000d4";

/// Of the prefab file, and of the prefab when it is open by itself.
pub const LAMP_ROOT: &str = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
pub const BULB: &str = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";

pub fn agent() -> EditSource {
    EditSource::agent("chat")
}

pub fn to_value(json: &Json) -> Value {
    serde_json::from_str(&json.to_compact_text()).unwrap()
}
pub fn to_json(value: &Value) -> Json {
    Json::parse(value.to_string().as_bytes()).unwrap()
}
/// Of a list or an object; what is not there has none.
pub fn count(value: &Value) -> usize {
    match value {
        Value::Null => 0,
        Value::Array(elements) => elements.len(),
        Value::Object(members) => members.len(),
        other => panic!("{other} has no elements"),
    }
}
pub fn text(value: &Value) -> &str {
    value
        .as_str()
        .unwrap_or_else(|| panic!("{value} is no text"))
}
pub fn uuid(text: &str) -> Uuid {
    Uuid::parse(text).unwrap()
}
pub fn at(x: f64) -> Value {
    json!({ "Transform": { "position": [x, 0.0, 0.0] } })
}
pub fn at_height(y: f64) -> Value {
    json!({ "Transform": { "position": [0.0, y, 0.0] } })
}
pub fn child_of(parent: &str) -> Value {
    json!({ "ChildOf": { "parent": parent } })
}

pub fn lamp_prefab() -> Value {
    lamp_prefab_with(Some(1.0))
}
/// The Lamp root, which a Bulb at this height is under.
pub fn lamp_prefab_with(bulb_height: Option<f64>) -> Value {
    let mut entities = vec![json!({
        "uuid": LAMP_ROOT, "name": "Lamp",
        "components": { "Transform": {}, "Mesh": { "mesh_asset_path": "engine://primitives/box" } },
    })];
    if let Some(height) = bulb_height {
        let mut components = at_height(height);
        components["ChildOf"] = json!({ "parent": LAMP_ROOT });
        entities.push(json!({ "uuid": BULB, "name": "Bulb", "components": components }));
    }
    json!({ "schema_version": 5, "entities": entities })
}
/// A Post and two lamps of the prefab.
pub fn yard_of_prefabs() -> Value {
    let lamp = |uuid, x| {
        let mut components = at(x);
        components["Prefab"] = json!({ "path": LAMP });
        json!({ "uuid": uuid, "name": "Lamp", "components": components })
    };
    let post = json!({ "uuid": POST, "name": "Post", "components": { "Transform": {} } });
    let entities = [post, lamp(FIRST_LAMP, 2.0), lamp(SECOND_LAMP, 4.0)];
    json!({ "schema_version": 5, "scene_name": "yard", "entities": entities })
}
/// A Post with one Lamp under it.
fn plain_yard() -> Value {
    json!({ "schema_version": 5, "scene_name": "yard", "entities": [
        { "uuid": POST, "name": "Post", "components": { "Transform": {} } },
        { "uuid": FIRST_LAMP, "name": "Lamp", "components": {
            "Transform": { "position": [0.0, 2.0, 0.0] }, "PointLight": {},
            "ChildOf": { "parent": POST },
        } },
    ] })
}

/// A ball that nothing slows down.
pub fn drifting(velocity: [f64; 3]) -> Value {
    json!({
        "RigidBody": {
            "gravity_scale": 0.0, "initial_linear_velocity_mps": velocity, "linear_damping_per_sec": 0.0,
        },
        "Collider": { "shape": "Sphere", "radius_m": 0.25 },
    })
}
/// A Mover that drifts along X, and a Post.
fn yard_with_mover() -> Value {
    let mut mover = drifting([1.0, 0.0, 0.0]);
    mover["Transform"] = json!({});
    json!({ "schema_version": 5, "scene_name": "yard", "entities": [
        { "uuid": MOVER, "name": "Mover", "components": mover },
        {
            "uuid": POST, "name": "Post",
            "components": { "Transform": { "position": [0.0, 0.0, 5.0] } },
        },
    ] })
}

pub struct Yard {
    /// `None` between two starts.
    commands: Option<EditorCommands>,
    pub folder: TempDir,
}

impl Yard {
    /// The game runs from the start.
    pub fn plain() -> Self {
        let mut yard = Self::closed();
        yard.write(YARD, &plain_yard());
        yard.open();
        yard
    }
    /// Paused, as in the Editor.
    pub fn with_prefabs() -> Self {
        let mut yard = Self::closed_with_prefabs();
        yard.open_paused();
        yard
    }
    pub fn closed_with_prefabs() -> Self {
        let yard = Self::closed();
        yard.write(LAMP, &lamp_prefab());
        yard.write(YARD, &yard_of_prefabs());
        yard
    }
    pub fn with_mover() -> Self {
        Self::of_scene(&yard_with_mover())
    }
    pub fn of_scene(scene: &Value) -> Self {
        let mut yard = Self::closed();
        yard.write(YARD, scene);
        yard.open();
        yard
    }
    fn closed() -> Self {
        Self {
            commands: None,
            folder: tempfile::tempdir().unwrap(),
        }
    }

    pub fn open(&mut self) {
        self.open_with(None, |_| {});
    }
    pub fn open_paused(&mut self) {
        self.open();
        self.runtime_mut().set_paused(true);
    }
    /// Paused, and content files that change are read again.
    pub fn open_with_hot_reload(&mut self) {
        self.open_with(None, |config| config.hot_reload = true);
        self.runtime_mut().set_paused(true);
        assert_eq!(self.reloaded_in_a_frame(), 0);
    }
    pub fn open_with(
        &mut self,
        game: Option<Box<dyn Game>>,
        change: impl FnOnce(&mut RuntimeConfig),
    ) {
        logging::start();
        logging::set_console(false);
        let history = History::new(History::DEFAULT_CAPACITY);
        let folder = |name| Some(self.folder.path().join(name));
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            scene: Some(YARD.to_owned()),
            hot_reload: false,
            ..RuntimeConfig::default()
        };
        let engine_content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../engine/content");
        config.files.content_root = Some(engine_content);
        config.files.game_content_root = folder("game");
        config.files.save_folder = folder("save");
        config.files.capture_folder = folder("capture");
        change(&mut config);
        let runtime = Runtime::new(config, game).expect("the yard opens");
        self.commands = Some(EditorCommands::new(runtime, history));
    }
    pub fn close(&mut self) {
        self.commands = None;
    }
    /// The next start of the Editor on the same files.
    pub fn reopen(&mut self) {
        self.close();
        self.open_paused();
    }

    pub fn commands(&self) -> &EditorCommands {
        self.commands.as_ref().expect("the yard is open")
    }
    pub fn commands_mut(&mut self) -> &mut EditorCommands {
        self.commands.as_mut().expect("the yard is open")
    }
    pub fn runtime(&self) -> &Runtime {
        self.commands().runtime()
    }
    pub fn runtime_mut(&mut self) -> &mut Runtime {
        self.commands_mut().runtime_mut()
    }
    pub fn world(&self) -> &World {
        &self.runtime().world
    }

    // Commands.

    pub fn invoke(
        &mut self,
        name: &str,
        params: &Value,
        source: &EditSource,
    ) -> Result<Value, String> {
        let answer = self.commands_mut().invoke(name, &to_json(params), source);
        answer
            .map(|answer| to_value(&answer))
            .map_err(|error| error.message)
    }
    #[track_caller]
    pub fn run_as(&mut self, source: &EditSource, name: &str, params: Value) -> Value {
        self.invoke(name, &params, source)
            .unwrap_or_else(|error| panic!("{name} {params}: {error}"))
    }
    #[track_caller]
    pub fn refusal_as(&mut self, source: &EditSource, name: &str, params: Value) -> String {
        match self.invoke(name, &params, source) {
            Ok(answer) => panic!("{name} {params} answered {answer}"),
            Err(error) => error,
        }
    }
    /// As the person does.
    #[track_caller]
    pub fn run(&mut self, name: &str, params: Value) -> Value {
        self.run_as(&EditSource::Person, name, params)
    }
    #[track_caller]
    pub fn refusal(&mut self, name: &str, params: Value) -> String {
        self.refusal_as(&EditSource::Person, name, params)
    }
    #[track_caller]
    pub fn agent_runs(&mut self, name: &str, params: Value) -> Value {
        self.run_as(&agent(), name, params)
    }
    #[track_caller]
    pub fn agent_refusal(&mut self, name: &str, params: Value) -> String {
        self.refusal_as(&agent(), name, params)
    }
    #[track_caller]
    pub fn undo(&mut self) -> Value {
        self.run("edit_undo", json!({}))
    }
    #[track_caller]
    pub fn undo_cleanly(&mut self) {
        assert_eq!(self.undo()["problems"], json!([]));
    }
    #[track_caller]
    pub fn redo_cleanly(&mut self) {
        assert_eq!(self.redo()["problems"], json!([]));
    }
    pub fn redo(&mut self) -> Value {
        self.run("edit_redo", json!({}))
    }
    #[track_caller]
    pub fn patch(&mut self, uuid: &str, components: Value) -> Value {
        self.run(
            "entity_patch",
            json!({ "uuid": uuid, "components": components }),
        )
    }
    #[track_caller]
    pub fn move_to(&mut self, uuid: &str, x: f64) {
        self.patch(uuid, at(x));
    }
    #[track_caller]
    pub fn agent_moves(&mut self, uuid: &str, x: f64) {
        let params = json!({ "uuid": uuid, "components": at(x) });
        self.agent_runs("entity_patch", params);
    }
    /// The uuid of the entity, or of the root when the command makes several.
    #[track_caller]
    pub fn make(&mut self, name: &str, params: Value) -> String {
        let made = self.run(name, params);
        let uuid = made.pointer("/entity_uuids/0").unwrap_or(&made["uuid"]);
        text(uuid).to_owned()
    }
    #[track_caller]
    pub fn save(&mut self) {
        self.run("scene_save", json!({}));
    }
    /// Loads the scene again from its file.
    #[track_caller]
    pub fn load_again(&mut self) {
        self.runtime_mut().load_scene(YARD).unwrap();
    }

    // The game.

    #[track_caller]
    pub fn step(&mut self, frames: u64) {
        assert_eq!(self.runtime_mut().step_frames(frames).unwrap(), frames);
    }
    /// Content files that changed.
    #[track_caller]
    pub fn reloaded_in_a_frame(&mut self) -> u64 {
        let before = self.runtime().stats().files_reloaded;
        self.step(1);
        self.runtime().stats().files_reloaded - before
    }
    /// Lets the game run for some frames and leaves it playing.
    #[track_caller]
    pub fn play(&mut self, frames: u64) {
        self.runtime_mut().set_paused(false);
        self.step(frames);
    }
    #[track_caller]
    pub fn play_and_pause(&mut self, frames: u64) {
        self.play(frames);
        self.runtime_mut().set_paused(true);
    }
    #[track_caller]
    pub fn stop(&mut self) {
        assert_eq!(self.run("sim_stop", json!({}))["stopped"], true);
    }
    /// As a system of the game would.
    pub fn game_moves(&mut self, uuid: &str, x: f64) {
        let entity = self.entity(uuid);
        let world = &mut self.runtime_mut().world;
        let moved = Transform::at(x, 0.0, 0.0);
        world.insert(entity, moved);
    }
    #[track_caller]
    pub fn game_opens(&mut self, scene: &str) {
        let request = SceneLoadRequest {
            path: Some(ScenePath::from_text(scene)),
            ..SceneLoadRequest::default()
        };
        self.runtime_mut().world.send_request(request);
        self.step(3);
        assert_eq!(self.runtime().scene_path(), Some(scene));
    }
    #[track_caller]
    pub fn rewind_to(&mut self, time_sec: f64) {
        self.runtime_mut().rewind_to(time_sec).unwrap();
        for _ in 0..200 {
            if !self.runtime().is_replaying() {
                return;
            }
            let end = self.runtime_mut().step_frame().unwrap();
            assert_eq!(end, FrameEnd::Continue);
        }
        panic!("the rewind does not end");
    }

    // What there is.

    pub fn has_edits(&self) -> bool {
        !self.runtime().scene_edits().is_empty()
    }
    pub fn find(&self, text: &str) -> Option<EntityId> {
        self.world().entities().find_by_uuid(uuid(text))
    }
    #[track_caller]
    pub fn entity(&self, text: &str) -> EntityId {
        self.find(text)
            .unwrap_or_else(|| panic!("{text} is not there"))
    }
    pub fn has(&self, uuid: &str) -> bool {
        self.find(uuid).is_some()
    }
    pub fn has_named(&self, name: &str) -> bool {
        self.world().find_by_name(name).is_some()
    }
    #[track_caller]
    pub fn uuid_of(&self, name: &str) -> String {
        let entity = self.world().find_by_name(name);
        let entity = entity.unwrap_or_else(|| panic!("no {name}"));
        self.world().entities().uuid(entity).unwrap().to_string()
    }
    #[track_caller]
    pub fn x_of(&self, uuid: &str) -> f64 {
        let entity = self.entity(uuid);
        self.world().expect::<Transform>(entity).position.x
    }
    #[track_caller]
    pub fn y_of(&self, uuid: &str) -> f64 {
        let entity = self.entity(uuid);
        self.world().expect::<Transform>(entity).position.y
    }
    pub fn children_named(&self, parent: &str, name: &str) -> Vec<String> {
        let parent = self.entity(parent);
        let world = self.world();
        let children = world.query::<(EntityId, &ChildOf, &Name)>();
        let of_name = children.iter().filter(|(child, _, label)| {
            label.name == name && world.parent_of(*child) == Some(parent)
        });
        let mut uuids: Vec<_> = of_name
            .map(|(child, ..)| world.entities().uuid(child).unwrap().to_string())
            .collect();
        uuids.sort();
        uuids
    }
    pub fn count_bulbs(&self, lamp: &str) -> usize {
        self.children_named(lamp, "Bulb").len()
    }
    #[track_caller]
    pub fn bulb_of(&self, lamp: &str) -> String {
        self.children_named(lamp, "Bulb").swap_remove(0)
    }
    /// Everything an edit of the yard can change: the saved fields of each entity, the unsaved edits and a tuning.
    pub fn capture(&self) -> Value {
        let world = self.world();
        let mut entities = json!({});
        for entity in world.entities().all() {
            let uuid = world.entities().uuid(entity).unwrap().to_string();
            entities[uuid] = to_value(&world.entity_to_json(entity, FieldFilter::Saved));
        }
        json!({
            "entities": entities,
            "scene_edits": to_value(&self.runtime().scene_edits().to_json()),
            "spring_bone": self.tuning("spring_bone"),
        })
    }
    pub fn tuning(&self, name: &str) -> Value {
        to_value(&self.world().tuning_to_json(name, FieldFilter::Saved))
    }

    // Files.

    pub fn file_of(&self, path: &str) -> PathBuf {
        let path = path.strip_prefix("game://").expect("a game path");
        self.folder.path().join("game").join(path)
    }
    fn content(&self) -> FileSystem {
        let mut files = FileSystem::default();
        files.mount_folder(
            "game",
            &self.folder.path().join("game"),
            0,
            Access::ReadWrite,
        );
        files
    }
    /// A scene gets all its files.
    pub fn write(&self, path: &str, content: &Value) {
        if path.ends_with(SCENE_SUFFIX) {
            return write_scene(&self.content(), path, &to_json(content)).unwrap();
        }
        let file = self.file_of(path);
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(file, to_json(content).to_canonical_text()).unwrap();
    }
    #[track_caller]
    pub fn read_text(&self, path: &str) -> String {
        std::fs::read_to_string(self.file_of(path)).unwrap()
    }
    /// A scene comes with all its entities.
    #[track_caller]
    pub fn read(&self, path: &str) -> Value {
        if path.ends_with(SCENE_SUFFIX) {
            return to_value(&read_scene(&self.content(), path).unwrap());
        }
        serde_json::from_str(&self.read_text(path)).unwrap()
    }
    /// The entity of that name in a scene or prefab; null when it has none.
    #[track_caller]
    pub fn read_entity(&self, path: &str, name: &str) -> Value {
        let file = self.read(path);
        let mut entities = file["entities"].as_array().unwrap().iter();
        let found = entities.find(|entity| entity["name"] == name);
        found.cloned().unwrap_or_default()
    }
}
