//! A scene that has just been loaded plays once its assets are there: its first tick waits until everything the scene
//! names is loaded, and its first picture until everything that tick spawned is loaded too. No tick runs in between, so
//! the simulation, a recording and a replay do not depend on how long the loading took.

use std::sync::Arc;
use std::time::{Duration, Instant};

use log::{error, info};
use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::reflect::NamedEnum;
use plana_gameplay::scene_loading::{LoadingScreenParams, SceneLoading};
use plana_platform::file_system::FileSystem;
use plana_render_extract::FrameRequest;
use plana_world::entity::EntityId;
use rustc_hash::FxHashSet;

use super::Runtime;
use super::frame::FrameSpan;
use super::level_streaming::UnitAssets;
use crate::scene_assets::SceneAssets;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum SceneStage {
    /// The first tick poses the characters and spawns what the scene file does not hold, such as the character of the
    /// player, so until then there is nothing to draw.
    #[default]
    AwaitsFirstTick,
    AwaitsFirstPicture,
    Shown,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SceneLoadProgress {
    pub stage: SceneStage,
    /// Grows while they load, because assets name more assets.
    pub assets: usize,
    pub loaded_assets: usize,
}

#[derive(Default)]
enum LoadingScreen {
    #[default]
    Closed,
    Open(String),
    Broken,
}

pub(super) struct LoadingScene {
    /// Of what stays in the world all the time.
    pub(super) assets: SceneAssets,
    /// Of what comes and goes.
    pub(super) units: UnitAssets,
    unit_entities: FxHashSet<EntityId>,
    stage: SceneStage,
    /// The assets of the world as it is now are not listed yet.
    world_changed: bool,
    began: Instant,
    progress: f32,
    screen: LoadingScreen,
    screen_shown_at: Option<Instant>,
}

impl LoadingScene {
    pub fn new(files: Arc<FileSystem>, assets: Arc<AssetManager>) -> Self {
        Self {
            assets: SceneAssets::new(files, assets),
            units: UnitAssets::default(),
            unit_entities: FxHashSet::default(),
            stage: SceneStage::default(),
            world_changed: true,
            began: Instant::now(),
            progress: 0.0,
            screen: LoadingScreen::Closed,
            screen_shown_at: None,
        }
    }

    fn all_assets(&self) -> impl Iterator<Item = &SceneAssets> {
        std::iter::once(&self.assets).chain(self.units.iter())
    }

    pub fn scene_surface_code(&self) -> impl Iterator<Item = &Arc<str>> {
        self.all_assets().flat_map(SceneAssets::surface_code)
    }

    /// Adds to a request what the particle effects of the scene show: none starts with an upload.
    pub fn add_coming_effects(&self, request: &mut FrameRequest) {
        for assets in self.all_assets() {
            request.coming_textures.extend(assets.effect_textures());
            request.coming_meshes.extend(assets.effect_meshes());
        }
    }

    fn count(&self) -> usize {
        self.assets.count() + self.units.iter().map(SceneAssets::count).sum::<usize>()
    }
    fn loaded_count(&self) -> usize {
        let units = self.units.iter().map(SceneAssets::loaded_count);
        self.assets.loaded_count() + units.sum::<usize>()
    }

    pub fn start_over(&mut self) {
        self.assets.clear();
        self.units.clear();
        self.unit_entities.clear();
        self.stage = SceneStage::AwaitsFirstTick;
        self.world_changed = true;
        self.began = Instant::now();
        self.progress = 0.0;
        if matches!(self.screen, LoadingScreen::Broken) {
            self.screen = LoadingScreen::Closed;
        }
    }
}

impl Runtime {
    pub fn scene_load_progress(&self) -> SceneLoadProgress {
        SceneLoadProgress {
            stage: self.loading.stage,
            assets: self.loading.count(),
            loaded_assets: self.loading.loaded_count(),
        }
    }

    /// A run on a deterministic clock loads each asset where it is used. A paused world is there to be looked at and
    /// edited, so it is drawn at once and its assets appear as they load.
    pub(super) fn waits_for_assets(&self, span: FrameSpan) -> bool {
        !span.deterministic && !self.simulation.paused
    }

    pub(super) fn is_scene_loading(&self, span: FrameSpan) -> bool {
        self.waits_for_assets(span) && self.loading.stage != SceneStage::Shown
    }

    pub(super) fn holds_ticks(&mut self, span: FrameSpan) -> bool {
        if !self.is_scene_loading(span) {
            return self.waits_for_level(span);
        }
        self.loading.stage == SceneStage::AwaitsFirstPicture || !self.load_scene_assets()
    }

    pub(super) fn holds_picture(&mut self, span: FrameSpan) -> Result<bool> {
        Ok(match self.loading.stage {
            SceneStage::AwaitsFirstTick => true,
            SceneStage::AwaitsFirstPicture => {
                self.waits_for_assets(span) && !self.is_first_picture_ready()?
            }
            SceneStage::Shown => false,
        })
    }

    /// Whether all are loaded.
    fn load_scene_assets(&mut self) -> bool {
        if std::mem::take(&mut self.loading.world_changed) {
            if !self.played_time().scene_started {
                self.divide_level();
                self.loading.unit_entities = self.list_level_entities();
            }
            let units = &self.loading.unit_entities;
            self.loading.assets.add_world(&self.world, units);
        }
        let is_level_ready = self.load_level_ahead();
        self.loading.assets.update() && is_level_ready
    }

    fn is_first_picture_ready(&mut self) -> Result<bool> {
        let params = self.world.tuning::<LoadingScreenParams>();
        let shortest = Duration::from_secs_f32(params.min_shown_sec);
        let is_shown_long_enough = self
            .loading
            .screen_shown_at
            .is_none_or(|shown_at| shown_at.elapsed() >= shortest);
        Ok(self.load_scene_assets() && self.prepare_first_picture()? && is_shown_long_enough)
    }

    /// The tick sees the game's own screens only, and a recording begins with them.
    pub(super) fn begin_first_tick(&mut self) {
        if self.loading.stage == SceneStage::AwaitsFirstTick {
            self.close_loading_screen();
            self.loading.stage = SceneStage::AwaitsFirstPicture;
            self.loading.world_changed = true;
        }
    }

    pub(super) fn note_picture_shown(&mut self, span: FrameSpan) {
        if std::mem::replace(&mut self.loading.stage, SceneStage::Shown) == SceneStage::Shown {
            return;
        }
        if !self.has_graphics() {
            self.assets.unload_unused();
        }
        self.loading.screen_shown_at = None;
        if self.waits_for_assets(span) {
            info!(
                "Scene '{}' ready after {:.2} s: {} assets",
                self.scene.path_or_empty(),
                self.loading.began.elapsed().as_secs_f64(),
                self.loading.count()
            );
            // The time spent on the first picture is not played.
            self.input.forget_waiting();
            self.pace.restart(&self.config);
            self.pace.last_frame = Instant::now();
        }
    }

    /// Shows the loading screen, or leaves the last picture where the game has none.
    pub(super) fn run_loading_frame(&mut self, span: FrameSpan) -> Result<()> {
        if self.waits_for_assets(span) {
            self.open_loading_screen_if_due();
        }
        if matches!(self.loading.screen, LoadingScreen::Open(_)) {
            self.update_ui(span.sec);
            self.draw_ui_alone()?;
        } else if self.waits_for_assets(span) {
            std::thread::sleep(Duration::from_millis(1));
        }
        if self.has_drawn() {
            self.give_picture_to_recording()?;
        }
        Ok(())
    }

    fn open_loading_screen_if_due(&mut self) {
        let params = self.world.tuning::<LoadingScreenParams>();
        let wait = Duration::from_secs_f32(params.show_after_sec);
        if self.viewer_camera().enabled || self.loading.began.elapsed() < wait {
            return;
        }
        let Some(path) = params.screen.as_ref().map(ToString::to_string) else {
            return;
        };
        let loaded = self.loading.loaded_count() as f32 / self.loading.count().max(1) as f32;
        // Loaded assets name more assets, so the count grows; the player sees no step back.
        self.loading.progress = self.loading.progress.max(loaded);
        self.world.set_resource(SceneLoading {
            progress: self.loading.progress,
        });
        let is_open = match &self.loading.screen {
            LoadingScreen::Closed => false,
            LoadingScreen::Open(open) => self.ui.world.is_screen_open(open),
            LoadingScreen::Broken => return,
        };
        if is_open {
            return;
        }
        if let Err(problem) = self.open_screen(&path) {
            error!("No loading screen: {}", problem.message);
            self.loading.screen = LoadingScreen::Broken;
            return;
        }
        self.loading.screen = LoadingScreen::Open(path);
        self.loading
            .screen_shown_at
            .get_or_insert_with(Instant::now);
    }

    pub(super) fn close_loading_screen(&mut self) {
        if !matches!(self.loading.screen, LoadingScreen::Open(_)) {
            return;
        }
        let LoadingScreen::Open(screen) = std::mem::take(&mut self.loading.screen) else {
            return;
        };
        self.world.set_resource(SceneLoading::default());
        if self.ui.world.is_screen_open(&screen)
            && let Err(problem) = self.ui.world.close_screen(&screen)
        {
            error!("The loading screen did not close: {}", problem.message);
        }
    }
}
