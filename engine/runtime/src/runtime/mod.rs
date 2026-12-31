mod capture;
mod changed_files;
mod content_check;
mod cook_levels;
mod frame;
mod frame_times;
mod graphics;
mod input;
mod inspect;
mod level_files;
mod level_streaming;
mod material_edits;
mod multiplayer;
mod particle_edits;
mod player_files;
mod replay;
mod restart;
mod restore_save;
mod saves;
mod scene_files;
mod scene_loading;
mod scenes;
mod sequence_preview;
mod speaker;
mod tick;
mod tunings;
mod ui;
mod ui_screens;
mod ui_text_input;
mod ui_videos;
mod viewer;

use std::cell::Cell;
use std::collections::BTreeSet;
use std::rc::Rc;
use std::sync::Arc;
use std::time::Instant;

use log::{error, info, warn};
use plana_ai::add_ai;
use plana_ai::navigation::add_navigation;
use plana_anim::engine::AnimationEngine;
use plana_asset::asset_manager::AssetManager;
use plana_core::error::{Result, ResultContext};
use plana_core::files::Files;
use plana_core::measuring::Measuring;
use plana_core::pacing::{FixedStepper, FramePacer};
use plana_core::uuid::Uuid;
use plana_gameplay::camera_rig::DrawnCameraInput;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::multiplayer::Multiplayer;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{SaveScope, SaveSlots};
use plana_net::LineConditions;
use plana_physics::ground_cover::register_ground_cover;
use plana_physics::physics_world::PhysicsWorld;
use plana_platform::crash::set_crash_report_note;
use plana_platform::file_system::FileSystem;
use plana_platform::platform::Platform;
use plana_render_extract::{ParticleEngine, RenderExtractor};
use plana_water::add_water;
use plana_world::audio_clock::AudioClock;
use plana_world::debug_draw::DebugDrawParams;
use plana_world::draw_pose::DrawnCamera;
use plana_world::input::actions::InputBindingsParams;
use plana_world::input::prompts::InputPromptParams;
use plana_world::player_settings::PlayerSettings;
use plana_world::scheduler::Scheduler;
use plana_world::time::{FixedTime, FrameTime, PlayedTime};
use plana_world::world::{TuningOwner, World};
use plana_world::world_systems::{ActiveCamera, add_world_systems};

use self::changed_files::WatchedContent;
use self::graphics::{Graphics, LostGraphics, RunningRecording};
use self::input::InputReader;
use self::level_streaming::{FarViewWork, LevelFileWork};
use self::material_edits::MaterialEdits;
use self::multiplayer::MultiplayerGame;
use self::particle_edits::ParticleEdits;
use self::replay::{InputRecorder, Replay, RewindTimeline};
use self::scene_loading::LoadingScene;
use self::scenes::{OpenScene, PlayStart};
use self::sequence_preview::PreviewState;
use self::ui::GameUi;
use self::viewer::ViewerPlaces;
use crate::config::RuntimeConfig;
use crate::interpolation::add_interpolation;
use crate::player_settings::{add_player_settings_systems, register_player_settings};
use crate::players::LocalPersons;
use crate::recording::DEFAULT_PERSON;
use crate::sequences::add_sequences;
use crate::sounds::add_sounds;
use crate::streaming::DividedLevel;

pub use self::capture::CAPTURE_VERSION;
pub use self::content_check::{ContentCheck, ContentProblem};
pub use self::frame::{FrameEnd, FrameStats, StartedFrame};
pub use self::frame_times::{FrameTimes, RepeatedTime, TimedFrame, megabytes};
pub(crate) use self::graphics::find_shader_compiler_of;
pub use self::graphics::{
    DrawingCost, DrawingCosts, DrawnKind, DrawnThing, FrameRecording, GroupCost, PictureSink,
    TOOL_LETTERS, UiImages,
};
pub use self::input::InputOwner;
pub use self::particle_edits::EditedEffect;
pub use self::replay::{
    RecordedChange, RecordedPlay, RewindPosition, StartedReplay, StartedRewind, StateDifference,
    find_state_differences,
};
pub use self::scene_files::{SavedScene, UnsavedScene};
pub use self::scene_loading::{SceneLoadProgress, SceneStage};
pub use self::scenes::StoppedPlay;
pub use self::sequence_preview::SequencePreview;
pub use self::ui::{GameViewArea, pointer_input};
pub use self::ui_text_input::{add_text_input, text_input_state};
pub use self::ui_videos::ShownPicture;

pub const PLAY_SPEED: std::ops::RangeInclusive<f64> = 0.05..=4.0;

/// Turns the time of the frames into ticks.
struct Pace {
    stepper: FixedStepper,
    pacer: FramePacer,
    last_frame: Instant,
}

impl Pace {
    fn new(config: &RuntimeConfig) -> Self {
        Self {
            stepper: FixedStepper::new(config.tick_sec(), config.max_ticks_per_frame),
            pacer: FramePacer::new(config.tick_sec()),
            last_frame: Instant::now(),
        }
    }
    /// The time spent on loading is not played.
    fn restart(&mut self, config: &RuntimeConfig) {
        self.stepper.reset();
        self.pacer = FramePacer::new(config.tick_sec());
    }
}

/// The time of the simulation, as tools control it.
struct Simulation {
    tick: u64,
    paused: bool,
    /// Ticks to run although it is paused.
    pending_steps: u32,
    play_speed: f64,
    /// How many edits the scene had when its navigation mesh was built.
    navigation_edits: u64,
}

/// One running engine.
pub struct Runtime {
    config: RuntimeConfig,
    game: Option<Box<dyn Game>>,
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
    content: WatchedContent,
    platform: Platform,
    pub world: World,
    systems: Scheduler,
    pace: Pace,
    simulation: Simulation,
    input: InputReader,
    scene: OpenScene,
    loading: LoadingScene,
    far_view: FarViewWork,
    level_files: LevelFileWork,
    particle_edits: ParticleEdits,
    material_edits: MaterialEdits,
    /// The save game or Fast Restart the scene was loaded with.
    loaded_save: Option<SaveScope>,
    play_start: Option<PlayStart>,
    sequence_preview: Option<PreviewState>,
    local_players: u32,
    /// A replay plays as the persons who were recorded; the next scene file is played by this machine's own again.
    own_persons: LocalPersons,
    local_persons: LocalPersons,
    settings_in_file: PlayerSettings,
    ui: GameUi,
    viewer_places: ViewerPlaces,
    graphics: Option<Graphics>,
    lost_graphics: Option<LostGraphics>,
    frame_recording: Option<RunningRecording>,
    /// How many frames were played that nobody asked a picture of.
    skipped_pictures: u64,
    /// How many settled pictures were taken.
    captures: u64,
    game_quits: bool,
    multiplayer: Option<MultiplayerGame>,
    /// Of the games to come too.
    line_conditions: LineConditions,
    recorder: InputRecorder,
    replay: Replay,
    /// The slots are those of a replayed play; the first tick played after it looks at the files again.
    save_slots_are_recorded: bool,
    rewind: Option<RewindTimeline>,
    reported_untaken_requests: BTreeSet<&'static str>,
    had_focus: bool,
    stats: FrameStats,
    times: FrameTimes,
    measuring: Option<Measuring>,
    details_asked_at: Cell<Option<Instant>>,
}

impl Runtime {
    pub fn new(config: RuntimeConfig, game: Option<Box<dyn Game>>) -> Result<Self> {
        Self::start(config, game)
            .inspect_err(|error| error!("Runtime did not start: {}", error.message))
    }

    #[expect(clippy::too_many_lines)]
    fn start(mut config: RuntimeConfig, game: Option<Box<dyn Game>>) -> Result<Self> {
        config.check()?;
        match &game {
            None => config.files.game_name.clear(),
            Some(game) if config.files.game_name.is_empty() => {
                game.name().clone_into(&mut config.files.game_name);
            }
            Some(_) => {}
        }
        let files = Arc::new(FileSystem::open(&config.files));
        let assets = Arc::new(AssetManager::new(files.clone()));
        let mut content = if config.hot_reload {
            WatchedContent::new(&files)
        } else {
            WatchedContent::default()
        };
        for manifest in config
            .asset_manifests
            .iter()
            .filter(|path| files.exists(path))
        {
            if let Err(error) = content.load_manifest(manifest, &files, &assets) {
                error!("{}; its cooked assets do not load", error.message);
            }
        }
        let seed = config.random_seed.unwrap_or_else(pick_random_seed);
        let (world, systems) = make_world(seed, &files, &assets, game.as_deref())?;
        let platform = Platform::new(config.platform.clone()).context("platform")?;
        let ui = GameUi::new(&config.ui, &files, &assets, &world, &platform).context("UI")?;
        let graphics = Graphics::start(&config, &files, &platform)?;
        let loading = LoadingScene::new(files.clone(), assets.clone());
        let default_persons = LocalPersons::of_owner(DEFAULT_PERSON);
        let local_players = config.possible_local_players(1);
        let mut runtime = Self {
            platform,
            pace: Pace::new(&config),
            simulation: Simulation {
                tick: 0,
                paused: false,
                pending_steps: 0,
                play_speed: 1.0,
                navigation_edits: 0,
            },
            config,
            game,
            files,
            assets,
            content,
            world,
            systems,
            input: InputReader::default(),
            scene: OpenScene::default(),
            loading,
            far_view: FarViewWork::default(),
            level_files: LevelFileWork::default(),
            particle_edits: ParticleEdits::default(),
            material_edits: MaterialEdits::default(),
            loaded_save: None,
            play_start: None,
            sequence_preview: None,
            local_players,
            own_persons: default_persons,
            local_persons: default_persons,
            settings_in_file: PlayerSettings::default(),
            ui,
            viewer_places: ViewerPlaces::default(),
            graphics,
            lost_graphics: None,
            frame_recording: None,
            skipped_pictures: 0,
            captures: 0,
            game_quits: false,
            multiplayer: None,
            line_conditions: LineConditions::default(),
            recorder: InputRecorder::default(),
            replay: Replay::default(),
            save_slots_are_recorded: false,
            rewind: None,
            reported_untaken_requests: BTreeSet::new(),
            had_focus: false,
            stats: FrameStats::default(),
            times: FrameTimes::watching_workers(),
            measuring: None,
            details_asked_at: Cell::new(None),
        };
        runtime.set_random_seed(seed);
        runtime.prepare_world()?;
        let person = match runtime.config.person {
            Some(person) => person,
            None if runtime.config.has_window() => runtime.read_or_make_player_profile(),
            None => DEFAULT_PERSON,
        };
        runtime.own_persons = LocalPersons::of_owner(person);
        runtime.local_persons = runtime.own_persons;
        if let Some(scene) = runtime.config.scene.clone() {
            runtime.load_first_scene(&scene)?;
        }
        if let Some(screen) = runtime.config.ui.screen.clone() {
            runtime.load_ui_screen(&screen)?;
        }
        runtime.watch_ui_files();
        runtime.watch_asset_sources();
        runtime.watch_shaders();
        runtime.pace.last_frame = Instant::now();
        info!(
            "Initialized Runtime ({}, dt={:.4}s)",
            if runtime.config.has_window() {
                "Window"
            } else {
                "Headless"
            },
            runtime.config.tick_sec()
        );
        Ok(runtime)
    }

    /// The values of the files in a world just made.
    fn prepare_world(&mut self) -> Result<()> {
        let time = FixedTime {
            step_sec: self.config.tick_sec(),
            delta_sec: self.config.tick_sec() as f32,
            deterministic: self.config.fixed_frame_sec().is_some(),
            ..FixedTime::default()
        };
        self.world.set_resource(time);
        if let Err(problems) = tunings::load_tuning_files(&mut self.world, &*self.files) {
            if !self.config.hot_reload {
                return Err(problems);
            }
            error!(
                "Tuning keeps its defaults until corrected: {}",
                problems.message
            );
        }
        self.watch_tuning_files();
        self.load_player_settings();
        let slots = self.list_save_slots();
        self.world.set_resource(SaveSlots { slots });
        if let Err(error) = self.open_speaker() {
            let problem = error.message;
            warn!("No audio output, ticks follow the OS clock: {problem}");
        }
        Ok(())
    }

    fn load_first_scene(&mut self, path: &str) -> Result<()> {
        let Err(error) = self.load_scene(path) else {
            return Ok(());
        };
        if !self.config.starts_empty_if_scene_is_broken {
            return Err(error.context(format!("initial scene '{path}'")));
        }
        self.content.note_problem(path, &error.message);
        error!(
            "Started with an empty world, because '{path}' did not load: {}",
            error.message
        );
        self.open_empty_scene("empty")
    }

    fn set_random_seed(&mut self, seed: u64) {
        self.world.set_seed(seed);
        set_crash_report_note(format!("random seed: {seed}"));
        info!("Random seed {seed} (--seed {seed} starts with it again)");
    }
    fn choose_random_seed(&mut self) {
        self.set_random_seed(self.config.random_seed.unwrap_or_else(pick_random_seed));
    }

    pub fn config(&self) -> &RuntimeConfig {
        &self.config
    }
    /// The name in the project of the game: several games without code of their own play the same library.
    pub fn game_name(&self) -> Option<&str> {
        let game = self.game.as_ref()?;
        let name = self.config.files.game_name.as_str();
        Some(if name.is_empty() { game.name() } else { name })
    }
    pub fn files(&self) -> &Arc<FileSystem> {
        &self.files
    }
    pub fn assets(&self) -> &Arc<AssetManager> {
        &self.assets
    }
    pub fn platform(&mut self) -> &mut Platform {
        &mut self.platform
    }
    pub fn systems(&mut self) -> &mut Scheduler {
        &mut self.systems
    }
    pub fn stats(&self) -> &FrameStats {
        &self.stats
    }
    /// The number of the next tick.
    pub fn tick(&self) -> u64 {
        self.simulation.tick
    }

    pub fn is_paused(&self) -> bool {
        self.simulation.paused
    }
    pub fn set_paused(&mut self, paused: bool) {
        self.simulation.paused = paused;
        if paused {
            self.open_whole_level();
        } else {
            self.simulation.pending_steps = 0;
        }
    }
    /// Runs this many ticks, one per frame, while the simulation is paused.
    pub fn step_while_paused(&mut self, ticks: u32) {
        if self.simulation.paused {
            self.simulation.pending_steps = self.simulation.pending_steps.saturating_add(ticks);
        }
    }
    pub fn pending_steps(&self) -> u32 {
        self.simulation.pending_steps
    }
    pub fn drop_pending_steps(&mut self) {
        self.simulation.pending_steps = 0;
    }
    pub fn play_speed(&self) -> f64 {
        self.simulation.play_speed
    }
    pub fn set_play_speed(&mut self, speed: f64) {
        self.simulation.play_speed = if speed.is_finite() {
            speed.clamp(*PLAY_SPEED.start(), *PLAY_SPEED.end())
        } else {
            1.0
        };
    }
}

/// 32 bits stay exact in every JSON reader and are short to type.
fn pick_random_seed() -> u64 {
    Uuid::new_random().low & 0xFFFF_FFFF
}

/// A world with the types of the engine and the game, and the systems that run over it.
fn make_world(
    seed: u64,
    files: &Arc<FileSystem>,
    assets: &Arc<AssetManager>,
    game: Option<&dyn Game>,
) -> Result<(World, Scheduler)> {
    let mut world = World::new(seed);
    let shared_files: Rc<dyn Files> = Rc::new(files.clone());
    world.prefabs.files = Some(shared_files.clone());
    world.register_tuning::<InputBindingsParams>(TuningOwner::Game);
    world.register_tuning::<InputPromptParams>(TuningOwner::Game);
    world.register_tuning::<DebugDrawParams>(TuningOwner::Engine);
    plana_gameplay::register_types(&mut world);
    register_player_settings(&mut world)?;
    world.set_resource(AudioClock::default());
    world.set_resource(PlayedTime::default());
    world.set_resource(FixedTime::default());
    world.set_resource(FrameTime::default());
    world.set_resource(ActiveCamera::default());
    world.set_resource(DrawnCamera::default());
    world.set_resource(DrawnCameraInput::default());
    world.set_resource(PlayerInputs::default());
    world.set_resource(Multiplayer::default());
    world.set_resource(DividedLevel::default());

    let mut systems = Scheduler::default();
    add_world_systems(&mut systems);
    add_player_settings_systems(&mut systems);
    PhysicsWorld::new(Some(assets.clone())).add_to(&mut world, &mut systems);
    plana_gameplay::add_systems(&mut systems);
    plana_anim::register_types(&mut world);
    world.set_service(AnimationEngine::new(assets.clone(), shared_files.clone()));
    plana_anim::add_systems(&mut systems);
    plana_render_extract::register_types(&mut world);
    plana_render_extract::add_systems(&mut systems);
    world.set_service(RenderExtractor::new(assets.clone(), shared_files.clone()));
    world.set_service(ParticleEngine::new(shared_files.clone()));
    register_ground_cover(&mut world);
    add_water(
        &mut world,
        &mut systems,
        shared_files.clone(),
        assets.clone(),
    );
    add_navigation(&mut world, &mut systems);
    add_ai(&mut world, &mut systems, shared_files);
    add_interpolation(&mut world, &mut systems);
    add_sounds(&mut world, &mut systems, files.clone(), assets.clone());
    add_sequences(&mut world, &mut systems, files.clone(), assets.clone());
    if let Some(game) = game {
        game.register_types(&mut GameTypes::new(&mut world));
        game.add_systems(&mut GameSystems::new(&mut systems, &world, game.name()));
    }
    systems
        .build()
        .and_then(|()| systems.check_components(&world))
        .context("the system schedule is invalid")?;
    world.check_view_models();
    Ok((world, systems))
}
