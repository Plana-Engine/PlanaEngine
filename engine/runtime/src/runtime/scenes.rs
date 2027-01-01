use std::rc::Rc;

use log::{error, warn};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_anim::engine::AnimationEngine;
use plana_anim::runtime::AnimationWorldState;
use plana_core::asset_path::ScenePath;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::{GameState, GameStateChangeRequest, SceneLoadRequest};
use plana_gameplay::player::MAX_PLAYER_SLOTS;
use plana_gameplay::save_game::SaveContents;
use plana_physics::ground_marks::GroundMarks;
use plana_physics::physics_world::PhysicsWorld;
use plana_render_extract::RenderExtractor;
use plana_world::draw_pose::DrawnCamera;
use plana_world::prefab::authoring::{apply_instance_edits, put_edits_into_scene};
use plana_world::scene::edits::SceneEditSet;
use plana_world::scene::{SCHEMA_VERSION, load_scene_with, resolve_file_names};
use plana_world::world::World;

use super::Runtime;
use super::cook_levels::find_cooked_navigation;
use super::level_files::begin_scene;
use super::level_streaming::LevelFileWork;
use super::particle_edits::{EFFECT_SUFFIX, is_effect_file, parse_effect};
use super::restore_save::restore_save;
use super::scene_files::{SceneInFiles, find_authored_root, is_prefab_file};
use crate::entity_bounds::measure_entities;
use crate::level_file::LevelFile;
use crate::players::{join_player, remove_local_player};
use crate::preview_stage::{spawn_particle_stage, spawn_prefab_stage};
use crate::recording::SceneText;
use crate::sounds::{Release, release_sounds, restart_sound_state};
use crate::streaming::DividedLevel;

/// The scene the world was made from, as its file was last read.
#[derive(Default)]
pub(super) struct OpenScene {
    /// `None` for a scene made empty.
    pub path: Option<String>,
    pub text: SceneText,
    pub edits: SceneEditSet,
    /// Counts how often the world was replaced.
    pub generation: u64,
    /// How many UUIDs the world had made when it was replaced. A recording of the play starts from there.
    pub uuid_counter: u64,
    /// How many the scene itself needed.
    pub uuids_made: u64,
    pub in_files: Option<SceneInFiles>,
    /// Of its files, when it was read from them.
    pub stamp: Option<u64>,
    /// What it was made from in place of its files.
    pub level: Option<Rc<LevelFile>>,
}

impl OpenScene {
    pub fn path_or_empty(&self) -> &str {
        self.path.as_deref().unwrap_or_default()
    }
}

/// Where the play began, which stopping it goes back to.
pub(super) struct PlayStart {
    /// `None` for a scene that has no file yet.
    pub scene: Option<String>,
    pub scene_name: String,
    pub required_game_module: Option<String>,
    pub tick: u64,
    /// The edits of that scene while the game has another one loaded; else they are the open scene's.
    pub scene_edits: SceneEditSet,
}

#[derive(Default)]
pub(super) struct SceneFile {
    pub path: Option<String>,
    pub text: SceneText,
    /// Every entity with its UUID. Null when there is a `level`.
    pub root: Json,
    pub stamp: Option<u64>,
    pub level: Option<Rc<LevelFile>>,
}

impl SceneFile {
    fn of_level(path: &str, level: Rc<LevelFile>) -> Self {
        Self {
            path: Some(path.to_owned()),
            text: SceneText::InLevel(level.clone()),
            level: Some(level),
            ..Self::default()
        }
    }
    /// Of a scene that no file has yet.
    pub fn without_file(root: Json) -> Self {
        Self {
            root,
            ..Self::default()
        }
    }
}

/// What stopping a play did.
#[derive(Clone, Debug, PartialEq)]
pub struct StoppedPlay {
    /// `None` for a scene that was made empty.
    pub scene: Option<String>,
    pub unsaved_entities: usize,
    /// Entities with edits made in a scene the play went to.
    pub discarded_entities: usize,
    /// Entities with edits that the scene file no longer has.
    pub skipped_entities: Vec<Uuid>,
}

pub(super) fn empty_scene(name: &str, required_game: Option<&str>) -> Json {
    let mut scene = json_object! {
        "schema_version": SCHEMA_VERSION, "scene_name": name, "entities": Json::array(),
    };
    if let Some(required_game) = required_game {
        scene.set("required_game_module", required_game);
    }
    scene
}

impl Runtime {
    /// The path of the open scene file; `None` for a scene made empty.
    pub fn scene_path(&self) -> Option<&str> {
        self.scene.path.as_deref()
    }
    /// Another number after every load of a scene.
    pub fn scene_generation(&self) -> u64 {
        self.scene.generation
    }
    pub fn scene_edits(&self) -> &SceneEditSet {
        &self.scene.edits
    }
    /// To change the scene and write down what changed in it.
    pub fn world_and_edits(&mut self) -> (&mut World, &mut SceneEditSet) {
        self.open_whole_level();
        (&mut self.world, &mut self.scene.edits)
    }

    /// Opens a scene file in place of everything that is loaded. Unsaved changes of an effect stay, whichever file is
    /// open.
    pub fn load_scene(&mut self, path: &str) -> Result<()> {
        let file = self.read_scene_to_play(path)?;
        if is_effect_file(path) && !self.unsaved_effects().contains_key(path) {
            self.take_effect_file(path, &Json::parse(file.text.read()?.as_bytes())?)?;
            self.forget_effect_edits(path);
        }
        let persons = std::mem::replace(&mut self.local_persons, self.own_persons);
        self.replace_world(file, SceneEditSet::default(), None, 0)
            .inspect_err(|_| self.local_persons = persons)?;
        self.stop_replay();
        self.reset_session();
        self.play_start = None;
        Ok(())
    }

    pub fn open_empty_scene(&mut self, name: &str) -> Result<()> {
        let file = SceneFile::without_file(empty_scene(name, None));
        self.leave_game();
        self.open_with_edits(file, SceneEditSet::default())
            .map(|_| ())
    }

    /// Opens a scene (`None`: one made empty) with these edits still unsaved. Returns the entities with edits that the
    /// file does not have.
    pub fn open_scene_with_edits(
        &mut self,
        path: Option<&str>,
        edits: SceneEditSet,
    ) -> Result<Vec<Uuid>> {
        let file = match path {
            Some(path) => self.read_scene(path)?,
            None => SceneFile::without_file(empty_scene("", None)),
        };
        self.open_with_edits(file, edits)
    }

    fn open_with_edits(&mut self, file: SceneFile, edits: SceneEditSet) -> Result<Vec<Uuid>> {
        let skipped = self.replace_world(file, edits, None, 0)?;
        self.stop_replay();
        self.reset_session();
        self.play_start = None;
        Ok(skipped)
    }

    /// For a scene without edits and without a save.
    pub(super) fn read_scene_to_play(&mut self, path: &str) -> Result<SceneFile> {
        match self.open_level_file(path) {
            Some(level) => Ok(SceneFile::of_level(path, level)),
            None => self.read_scene(path),
        }
    }

    pub(super) fn read_scene(&self, path: &str) -> Result<SceneFile> {
        if is_prefab_file(path) || is_effect_file(path) {
            let text = self.read_scene_text(path).context("scene")?;
            return self.scene_file(Some(path.to_owned()), text);
        }
        // Before they are read: files that are written meanwhile are not those that were read.
        let stamp = self.stamp_scene(path);
        let root = plana_core::scene_files::read_scene(&*self.files, path).context("scene")?;
        let file = self.scene_of(path.to_owned(), root.to_canonical_text(), root)?;
        Ok(SceneFile { stamp, ..file })
    }

    fn scene_of(&self, path: String, text: String, mut root: Json) -> Result<SceneFile> {
        resolve_file_names(&self.world, &mut root, "").context(&path)?;
        Ok(SceneFile {
            path: Some(path),
            text: text.into(),
            root,
            ..SceneFile::default()
        })
    }

    pub(super) fn scene_file(&self, path: Option<String>, text: String) -> Result<SceneFile> {
        let root = match &path {
            None => empty_scene(
                &self.world.scene_name,
                self.world.required_game_module.as_deref(),
            ),
            Some(path) if is_effect_file(path) => {
                parse_effect(path, text.as_bytes())?;
                empty_scene(file_name(path).trim_end_matches(EFFECT_SUFFIX), None)
            }
            Some(path) => {
                let root = Json::parse(text.as_bytes())
                    .context(format!("scene: '{path}' is not valid JSON"))?;
                if !root.is_object() {
                    bail!("scene: '{path}' must hold a JSON object");
                }
                return self.scene_of(path.clone(), text, root);
            }
        };
        Ok(SceneFile {
            path,
            text: text.into(),
            root,
            ..SceneFile::default()
        })
    }

    /// The open scene without its file, which may be gone or broken by now.
    pub(super) fn scene_as_last_read(&self) -> Result<SceneFile> {
        let text = self.scene.text.read()?;
        self.scene_file(self.scene.path.clone(), text.to_string())
    }

    /// Makes the world from the scene with the edits on it. Returns the entities with edits that the file does not have.
    pub(super) fn replace_world(
        &mut self,
        mut file: SceneFile,
        edits: SceneEditSet,
        save: Option<SaveContents>,
        uuid_counter: u64,
    ) -> Result<Vec<Uuid>> {
        if file.level.is_some() {
            self.load_world(file, &edits, save, uuid_counter)?;
            self.set_scene_edits(edits);
            return Ok(Vec::new());
        }
        if let Some(path) = &file.path {
            self.check_prefab_file(path, &file.root)?;
        }
        let root = std::mem::take(&mut file.root);
        let edited = put_edits_into_scene(&self.world, &*self.files, root, edits.clone());
        file.root = edited.scene;
        let loaded = self.load_world(file, &edited.instance_edits, save, uuid_counter);
        if edits.is_empty() {
            loaded?;
        } else {
            loaded.context("scene with its unsaved edits")?;
        }
        self.set_scene_edits(edits);
        Ok(edited.skipped)
    }

    pub(super) fn set_scene_edits(&mut self, mut edits: SceneEditSet) {
        if edits.opening == 0 {
            edits.opening = self.scene.generation;
        }
        self.scene.edits = edits;
    }

    /// Leaves everything as it was when the scene does not load. `uuid_counter` is 0 for a play that starts anew.
    pub(super) fn load_world(
        &mut self,
        file: SceneFile,
        instance_edits: &SceneEditSet,
        save: Option<SaveContents>,
        uuid_counter: u64,
    ) -> Result<()> {
        let counter_before = self.world.uuid_counter();
        self.world.set_uuid_counter(uuid_counter);
        let loaded = match &file.level {
            Some(level) => begin_scene(&mut self.world, level),
            None => load_scene_with(&mut self.world, &file.root, &|world| {
                apply_instance_edits(world, instance_edits)
            }),
        };
        loaded.inspect_err(|_| self.world.set_uuid_counter(counter_before))?;
        let uuids_made = self.world.uuid_counter().wrapping_sub(uuid_counter);
        let SceneFile {
            path,
            text,
            stamp,
            level,
            ..
        } = file;
        // A scene made empty has no player until it is played.
        let players_join = path.is_some() || save.is_some();
        self.spawn_preview_stage(path.as_deref().unwrap_or_default());
        if let Some(save) = save {
            let seats = self.config.possible_local_players(MAX_PLAYER_SLOTS as u32);
            restore_save(&mut self.world, save, self.local_persons.first(seats));
        }
        let generation = self.scene.generation + 1;
        let closed = std::mem::replace(
            &mut self.scene,
            OpenScene {
                path,
                text,
                generation,
                uuid_counter,
                uuids_made,
                stamp,
                level,
                ..OpenScene::default()
            },
        );
        if closed.path != self.scene.path {
            self.unwatch_closed_scene(closed.path_or_empty());
        }
        self.loading.start_over();
        self.watch_open_scene();
        self.move_viewer_camera_to_open_scene();
        self.set_scene_edits(SceneEditSet::default());
        self.loaded_save = None;
        let played = self.played_time_mut();
        played.scene_ticks = 0;
        played.scene_started = false;
        self.recorder.start_with_next_tick();
        self.forget_derived_state();
        self.forget_what_was_shown();
        release_sounds(&mut self.world, Release::SoundsOfScene);
        restart_sound_state(&mut self.world);
        if players_join {
            self.join_local_players(0);
        }
        self.enter_multiplayer_scene();
        self.warn_about_missing_game();
        Ok(())
    }

    /// Around a prefab or a particle effect that is opened by itself.
    fn spawn_preview_stage(&mut self, path: &str) {
        if is_prefab_file(path) {
            let world = &self.world;
            let parts = find_authored_root(world).map(|root| world.with_descendants(&[root]));
            let bounds = parts.and_then(|parts| measure_entities(world, &self.assets, &parts));
            spawn_prefab_stage(&mut self.world, &bounds.unwrap_or_default());
        } else if is_effect_file(path) {
            let files = self.files.clone();
            if let Some(effect) = self.effect_library().get_or_load(path, &*files) {
                spawn_particle_stage(&mut self.world, &effect);
            }
        }
    }

    /// What the modules made from the scene before: bodies, marks on the ground, poses, particles, the light of
    /// probes and navigation.
    fn forget_derived_state(&mut self) {
        let cooked = find_cooked_navigation(self.files.clone(), self.scene.path_or_empty());
        if let Some(physics) = self.world.resource_mut::<PhysicsWorld>() {
            physics.reset();
        }
        if let Some(animation) = self.world.service_mut::<AnimationEngine>() {
            animation.drop_shared_caches();
        }
        self.world.set_resource(AnimationWorldState::default());
        self.world.set_resource(GroundMarks::default());
        self.world.set_resource(DividedLevel::default());
        self.level_files = LevelFileWork::default();
        self.restart_effects();
        if let Some(graphics) = &mut self.graphics {
            graphics.forget_light_of_last_scene();
        }
        if let Some(navigation) = self.world.resource_mut::<NavigationState>() {
            // Counts mesh versions from the start again, so that a replay in another engine agrees with it.
            *navigation = NavigationState::default();
            if let Some(cooked) = cooked {
                navigation.set_cooked_tiles(cooked);
            }
        }
    }

    /// The mesh that stood while the scene was edited does not fit the edits: the first tick played builds it again.
    pub(super) fn drop_navigation_of_edited_scene(&mut self, play_starts: bool) {
        let edits = self.scene.edits.record_count();
        let Some(navigation) = self.world.resource_mut::<NavigationState>() else {
            return;
        };
        if !navigation.is_built() {
            self.simulation.navigation_edits = edits;
        } else if play_starts && self.simulation.navigation_edits != edits {
            navigation.reset();
        }
    }

    /// What was drawn before is no pose to blend from, and the time of loading is not played.
    pub(super) fn forget_what_was_shown(&mut self) {
        let drawn = self.world.resource::<DrawnCamera>();
        // The count of view cuts goes on.
        let view_cut_serial = drawn.map_or(0, |drawn| drawn.view_cut_serial);
        self.world.set_resource(DrawnCamera {
            view_cut_serial,
            ..DrawnCamera::default()
        });
        self.start_time_and_motion_anew();
    }

    /// The next frame has nothing before it: no input, no time and no places that things moved from.
    pub(super) fn start_time_and_motion_anew(&mut self) {
        self.input.forget_waiting();
        self.pace.restart(&self.config);
        if let Some(extractor) = self.world.service_mut::<RenderExtractor>() {
            extractor.motion_history.clear();
        }
    }

    pub(super) fn warn_about_missing_game(&self) {
        let Some(required) = self.world.required_game_module.as_deref() else {
            return;
        };
        let running = self.game_name();
        if running == Some(required) {
            return;
        }
        let running = match running {
            None => "no game module is attached".to_owned(),
            Some(running) => format!("'{running}' is attached"),
        };
        warn!(
            "Scene '{}' requires game module '{required}' but {running}; its game-rule interactions are inactive. \
             Launch the game executable that provides '{required}' (see its .plana file).",
            self.world.scene_name
        );
    }

    /// Loads a scene as part of the play: the edits of the scene the play began in stay for when it comes back.
    pub(super) fn go_to_scene(
        &mut self,
        path: Option<&str>,
        save: Option<SaveContents>,
        uuid_counter: u64,
    ) -> Result<Vec<Uuid>> {
        let is_same = path == self.scene_path();
        let is_play_start = |start: &PlayStart, scene| start.scene.as_deref() == scene;
        let start = self.play_start.as_ref();
        let returns_to_start = !is_same && start.is_some_and(|start| is_play_start(start, path));
        let edits = match start {
            _ if is_same => self.scene.edits.clone(),
            Some(start) if returns_to_start => start.scene_edits.clone(),
            _ => SceneEditSet::default(),
        };
        let is_unchanged = edits.is_empty() && save.is_none();
        let start = start.filter(|_| path.is_none() && returns_to_start);
        let start = start
            .map(|start| empty_scene(&start.scene_name, start.required_game_module.as_deref()));
        let read = |runtime: &mut Self, path: &str| {
            if is_unchanged {
                runtime.read_scene_to_play(path)
            } else {
                runtime.read_scene(path)
            }
        };
        let file = match path {
            None => match start {
                Some(root) => Ok(SceneFile::without_file(root)),
                None => self.scene_file(None, String::new()),
            },
            Some(path) => match read(self, path) {
                Err(error) if is_same => {
                    let problem = error.message;
                    warn!("The scene goes on as its file was last read: {problem}");
                    self.scene_as_last_read()
                }
                read => read,
            },
        }?;
        let left_scene = self.scene.path.clone();
        let left_edits = self.scene.edits.clone();
        let skipped = self.replace_world(file, edits, save, uuid_counter)?;
        if is_same {
            return Ok(skipped);
        }
        match &mut self.play_start {
            Some(start) if returns_to_start => start.scene_edits = SceneEditSet::default(),
            Some(start) if is_play_start(start, left_scene.as_deref()) => {
                start.scene_edits = left_edits;
                return Ok(skipped);
            }
            _ => {}
        }
        if !left_edits.is_empty() {
            let left_scene = left_scene.unwrap_or_default();
            warn!(
                "Unsaved edits of {} entities in '{left_scene}' are gone",
                left_edits.len()
            );
        }
        Ok(skipped)
    }

    pub(super) fn load_scene_and_keep_resources(&mut self, path: &str) -> Result<()> {
        let kept = self.world.copy_resources_kept_across_scenes();
        // Links in the kept resources must not find what the next scene spawns.
        let loaded = self.go_to_scene(Some(path), None, self.world.uuid_counter());
        for set in kept {
            set(&mut self.world);
        }
        loaded.map(|_| ())
    }

    pub(super) fn load_asked_scene(&mut self, request: SceneLoadRequest) {
        let asked = request.path.as_ref().map(ScenePath::as_str);
        let Some(path) = asked.or(self.scene_path()).map(str::to_owned) else {
            error!("SceneLoadRequest refused: it names no scene and none is loaded");
            return;
        };
        if let Err(problem) = self.load_scene_and_keep_resources(&path) {
            let problem = problem.message;
            error!("SceneLoadRequest for '{path}' failed: {problem}");
        } else if let Some(next) = request.next_state {
            self.world.send_request(GameStateChangeRequest { next });
        }
    }

    /// The game has moved on from the scene as it was edited, and was not stopped yet.
    pub fn has_play_started(&self) -> bool {
        self.play_start.is_some()
    }
    /// The edits of the scene that stopping goes back to, while the game has another one loaded.
    pub fn edits_of_left_scene(&self) -> Option<&SceneEditSet> {
        let start = self.play_start.as_ref();
        start
            .filter(|_| self.has_play_left_its_scene())
            .map(|start| &start.scene_edits)
    }

    /// Whether the game has another scene loaded than the one the play began in.
    fn has_play_left_its_scene(&self) -> bool {
        self.play_start
            .as_ref()
            .is_some_and(|start| start.scene.as_deref() != self.scene_path())
    }

    /// Goes back to the scene as it was before the play or the preview of a sequence, paused. `None` when there was
    /// neither.
    pub fn stop_play(&mut self) -> Result<Option<StoppedPlay>> {
        self.replay.check_not_playing("stopping play")?;
        let (scene, tick) = match &self.play_start {
            Some(start) => (start.scene.clone(), start.tick),
            None if self.sequence_preview.is_some() => {
                (self.scene.path.clone(), self.simulation.tick)
            }
            None => return Ok(None),
        };
        self.stop_replay();
        self.leave_game();
        let discarded_entities = if self.has_play_left_its_scene() {
            self.scene.edits.len()
        } else {
            0
        };
        // A scene that opens paused is read as a whole.
        let was_paused = std::mem::replace(&mut self.simulation.paused, true);
        let skipped_entities = self
            .go_to_scene(scene.as_deref(), None, 0)
            .inspect_err(|_| self.simulation.paused = was_paused)
            .context("stop")?;
        release_sounds(&mut self.world, Release::AllSounds);
        self.reset_session();
        self.simulation.tick = tick;
        self.choose_random_seed();
        self.rewind = None;
        self.play_start = None;
        self.simulation.pending_steps = 0;
        self.set_paused(true);
        Ok(Some(StoppedPlay {
            scene,
            unsaved_entities: self.scene.edits.len(),
            discarded_entities,
            skipped_entities,
        }))
    }

    /// One player, no menu, and no state of the game, as when the program starts.
    fn reset_session(&mut self) {
        self.platform.reset_game_input();
        self.sequence_preview = None;
        self.played_time_mut().game_sec = 0.0;
        self.set_local_players(1);
        self.reset_ui();
        if let Some(state) = self.world.resource_mut::<GameState>() {
            state.go_on_in(None, None);
        }
    }

    pub(super) fn set_local_players(&mut self, count: u32) {
        let count = self.config.possible_local_players(count);
        let before = std::mem::replace(&mut self.local_players, count);
        self.platform.set_local_player_count(count as usize);
        // Player 0 joins when the scene loads or first plays.
        self.join_local_players(1);
        for slot in count..before {
            remove_local_player(&mut self.world, slot);
        }
    }

    pub(super) fn join_local_players(&mut self, first_slot: u32) {
        // The host tells the other machines who plays.
        if self.world.entities().is_host() {
            for slot in first_slot..self.local_players {
                join_player(&mut self.world, self.local_persons.at(slot), Some(slot));
            }
        }
    }
}
