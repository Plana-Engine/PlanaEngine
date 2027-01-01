//! Brings the parts of a level into the world and parks them as the game goes, and loads their files ahead.

use std::collections::BTreeSet;
use std::path::Path;
use std::sync::{Arc, OnceLock};

use log::{info, warn};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_asset::asset_manager::AssetManager;
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::background;
use plana_core::blocking;
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_physics::physics_world::{MeshShape, PhysicsWorld};
use plana_platform::disk::path_text;
use plana_render_extract::FrameRequest;
use plana_world::draw_pose::DrawnCamera;
use plana_world::entity::EntityId;
use plana_world::world::{ParkedEntities, World};
use rustc_hash::FxHashSet;

use super::Runtime;
use super::frame::FrameSpan;
use crate::asset_cooking::{CookProcess, find_cooker};
use crate::config::GAME_MANIFEST;
use crate::far_view::mesh_of;
use crate::level_file::{Comparison, LevelWriting, ParkedUnit, UnitFile};
use crate::scene_assets::SceneAssets;
use crate::streaming::{
    DividedLevel, LevelChange, UnitNeed, UnitNeeds, find_navigation_area, list_navigation_agents,
};

/// What is loaded for the units of the divided level, by their place in it.
#[derive(Default)]
pub(super) struct UnitAssets(Vec<Option<LoadedUnit>>);

struct LoadedUnit {
    assets: SceneAssets,
    /// Made once the assets are there.
    shapes: Option<Vec<Arc<MeshShape>>>,
    /// Read ahead while the unit is parked, for whoever brings it in.
    values: Option<UnitValues>,
}

/// Empty until they are read. The inner one is `None` when the disk failed.
type UnitValues = Arc<OnceLock<Option<Arc<ParkedEntities>>>>;

fn read_values(file: Arc<UnitFile>) -> UnitValues {
    let values = UnitValues::default();
    let read = values.clone();
    blocking::spawn("level.read", move || {
        let _ = read.set(file.read());
    });
    values
}

/// What the background does with the file of the level.
#[derive(Default)]
pub(super) struct LevelFileWork {
    pub writing: Option<LevelWriting>,
    /// All of the level, by their places in the file that is written.
    pub entities: Vec<(EntityId, Uuid)>,
    comparing: Vec<Comparison>,
}

impl UnitAssets {
    pub fn clear(&mut self) {
        self.0.clear();
    }
    pub fn iter(&self) -> impl Iterator<Item = &SceneAssets> {
        self.0.iter().flatten().map(|unit| &unit.assets)
    }
}

/// What the engine does for the far view of the level.
#[derive(Default)]
pub(super) struct FarViewWork {
    /// The keys of all meshes of the level when they were last ordered.
    pub ordered: Vec<String>,
    cooking: Option<CookProcess>,
    /// Those that the last picture had or prepared.
    meshes: FxHashSet<StringId>,
}

/// The tick that needs a shape waits for it.
fn make_shapes(
    world: &World,
    assets: &Arc<AssetManager>,
    needs: &UnitNeeds,
) -> Vec<Arc<MeshShape>> {
    let Some(physics) = world.resource::<PhysicsWorld>() else {
        return Vec::new();
    };
    let meshes = needs.collider_meshes.iter();
    let shapes =
        meshes.flat_map(|(collider, motion, scale)| physics.mesh_shapes(collider, *motion, *scale));
    let shapes: Vec<_> = shapes.collect();
    for shape in &shapes {
        let (shape, assets) = (shape.clone(), assets.clone());
        background::spawn("physics.make_shape", move || shape.make(Some(&assets)));
    }
    shapes
}

impl Runtime {
    pub(super) fn divided_level(&self) -> &DividedLevel {
        let level = self.world.resource::<DividedLevel>();
        level.expect("the world was made with it")
    }

    /// The level out of the world, to change both.
    pub(super) fn change_level<R>(
        &mut self,
        change: impl FnOnce(&mut DividedLevel, &mut World) -> R,
    ) -> R {
        let level = self.world.resource_mut::<DividedLevel>();
        let mut level = std::mem::take(level.expect("the world was made with it"));
        let changed = change(&mut level, &mut self.world);
        self.world.set_resource(level);
        changed
    }

    fn has_play_begun_in_scene(&self) -> bool {
        self.played_time().scene_started
    }

    /// Until the first tick is played the level can still be edited, so it is divided once more then.
    pub(super) fn divide_level(&mut self) {
        if let Some(file) = self.scene.level.clone() {
            self.begin_level_from_file(&file);
            return;
        }
        self.world.sync_transforms();
        let scene = self.scene.path_or_empty();
        let (level, mut order) = DividedLevel::divide(&mut self.world, &self.assets, scene);
        if let Some(navigation) = self.world.resource_mut::<NavigationState>() {
            navigation.set_area(None, &[]);
        }
        self.world.set_resource(level);
        if self.has_graphics() && self.far_view.ordered != order.all_keys {
            self.far_view.ordered.clone_from(&order.all_keys);
            self.keep_uncooked(&mut order);
            self.order_far_meshes(order);
        }
    }

    fn keep_uncooked(&self, order: &mut FarMeshOrder) {
        order
            .wanted
            .retain(|(key, _)| self.assets.cooked_kind(key).is_none());
    }

    /// The far view fills in when they are there. A package has them all.
    fn order_far_meshes(&mut self, mut order: FarMeshOrder) {
        if order.wanted.is_empty() {
            return;
        }
        let count = order.wanted.len();
        let Some(cooker) = self.config.asset_cooker.clone().or_else(find_cooker) else {
            warn!("{count} meshes of the far view are not cooked, and there is no cooker here");
            return;
        };
        let manifest = self.files.resolve_mounted_write_path(GAME_MANIFEST);
        let Some(cooked) = manifest.as_deref().and_then(Path::parent) else {
            return;
        };
        self.find_meshes_of(&mut order);
        info!("The far view of the level needs {count} more meshes");
        self.far_view.cooking = CookProcess::start_far_meshes(&cooker, order, cooked)
            .inspect_err(|error| warn!("The far view stays empty: {}", error.message))
            .ok();
    }

    pub(super) fn find_meshes_of(&self, order: &mut FarMeshOrder) {
        let meshes = order.wanted.iter().flat_map(|(_, it)| &it.meshes);
        let meshes: BTreeSet<_> = meshes.cloned().collect();
        let files = meshes.into_iter().filter_map(|mesh| {
            let file = self
                .files
                .find_loose_file(&self.assets.cooked_path(&mesh)?)?;
            Some((mesh, path_text(&file)))
        });
        order.cooked_files = files.collect();
    }

    /// The merged meshes that no manifest has of a scene that was loaded into `world` alone.
    pub(super) fn count_missing_far_meshes(&self, world: &mut World, scene: &str) -> usize {
        world.sync_transforms();
        let (_, mut order) = DividedLevel::divide(world, &self.assets, scene);
        self.keep_uncooked(&mut order);
        order.wanted.len()
    }

    pub(super) fn take_in_far_meshes(&mut self) {
        let cooking = self.far_view.cooking.as_mut();
        let Some(report) = cooking.and_then(CookProcess::take_report) else {
            return;
        };
        self.far_view.cooking = None;
        let loaded = report.and_then(|_| self.load_asset_manifest(GAME_MANIFEST));
        match loaded {
            Ok(()) => info!("The far view of the level is there"),
            Err(error) => warn!("The far view stays empty: {}", error.message),
        }
    }

    /// Adds to a request what stands in the picture for the parked parts of the level.
    pub(super) fn add_far_view(&self, request: &mut FrameRequest) {
        let level = self.divided_level();
        let viewer = self.viewer_camera();
        let viewer = viewer.pose.as_ref().filter(|_| viewer.enabled);
        let game_camera = || {
            let camera = self.world.resource::<DrawnCamera>();
            camera.map(|camera| camera.pose.position)
        };
        let viewer = viewer.map(|pose| pose.position).or_else(game_camera);
        let far = level.show_far_view(viewer.unwrap_or_default());
        let is_cooked = |mesh: &StringId| self.assets.cooked_kind(mesh.text()).is_some();
        let objects = far.objects.into_iter();
        let objects = objects.filter(|object| mesh_of(object).as_ref().is_some_and(is_cooked));
        request.more_objects.extend(objects);
        request.far_lights = far.lights;
        request.light_glows = far.glows;
        let coming = far.coming.into_iter().filter(is_cooked);
        request.coming_meshes.extend(coming);
    }

    /// Lets go of the meshes of the last picture that this one has not and whose place in the level is far.
    pub(super) fn drop_passed_far_meshes(&mut self, request: &mut FrameRequest) {
        let drawn = request.more_objects.iter().filter_map(mesh_of);
        let now: FxHashSet<_> = drawn.chain(request.coming_meshes.iter().copied()).collect();
        let before = std::mem::replace(&mut self.far_view.meshes, now);
        let gone = before.difference(&self.far_view.meshes).copied();
        request.gone_meshes = gone.collect();
    }

    /// At the start of each tick in which time passes.
    pub(super) fn stream_level(&mut self) {
        let play_began = self.has_play_begun_in_scene();
        if !play_began {
            self.divide_level();
        }
        if !self.divided_level().is_empty() {
            let mut change = if play_began {
                self.let_go_of_what_files_have();
                let game_sec = self.played_time().game_sec;
                self.change_level(|level, world| level.follow_viewers(world, game_sec))
            } else if self.scene.level.is_none() && self.divided_level().begins_whole(&self.world) {
                LevelChange::default()
            } else {
                self.change_level(DividedLevel::park_everything);
                self.write_level_file();
                self.change_level(DividedLevel::begin_play)
            };
            self.level_files.comparing.append(&mut change.to_compare);
            let origin = self.divided_level().navigation_origin();
            let area = find_navigation_area(&self.world, origin.unwrap_or_default(), play_began);
            let agents = list_navigation_agents(&self.world);
            if let (Some(area), Some(navigation)) =
                (area, self.world.resource_mut::<NavigationState>())
            {
                navigation.set_area(Some(area), &agents);
            }
            self.tell_level_change(&change);
        }
    }

    /// Whoever parked them has compared them in the background by now.
    fn let_go_of_what_files_have(&mut self) {
        let is_written = self
            .level_files
            .writing
            .as_mut()
            .and_then(LevelWriting::take_result);
        match is_written {
            Some(true) => self.take_level_file(),
            Some(false) => self.level_files.writing = None,
            None => {}
        }
        let comparing = std::mem::take(&mut self.level_files.comparing).into_iter();
        let (done, comparing) = comparing.partition(Comparison::is_done);
        self.level_files.comparing = comparing;
        let units = self.loading.units.0.len();
        for comparison in &done {
            let values = self.change_level(|level, world| level.take_comparison(world, comparison));
            // They may be needed again soon.
            if comparison.unit < units
                && let Some(loaded) = &mut self.loading.units.0[comparison.unit]
                && let Some(values) = values
            {
                loaded.values = Some(Arc::new(OnceLock::from(Some(values))));
            }
        }
    }

    pub(super) fn list_level_entities(&self) -> FxHashSet<EntityId> {
        self.divided_level().list_entities(&self.world)
    }

    /// For what a game does with the entities of the whole level at once. What was parked is parked again after it.
    pub fn with_whole_level<R>(&mut self, act: impl FnOnce(&mut Self) -> R) -> R {
        self.with_level_where(|_, _| true, act)
    }

    pub(super) fn with_level_where<R>(
        &mut self,
        is_wanted: impl Fn(&World, &ParkedUnit) -> bool,
        act: impl FnOnce(&mut Self) -> R,
    ) -> R {
        self.open_whole_level();
        let generation = self.scene.generation;
        let units = self.change_level(|level, world| level.bring_in_where(world, is_wanted));
        let done = act(self);
        if !units.is_empty() && self.scene.generation == generation {
            let mut parked = self.change_level(|level, world| level.park_again(world, units));
            self.level_files.comparing.append(&mut parked);
        }
        done
    }

    /// Whether the files of all that the next tick has in the world are loaded.
    pub(super) fn load_level_ahead(&mut self) -> bool {
        let play_began = self.has_play_begun_in_scene();
        let level = self.divided_level();
        let needs = level.list_needs(&self.world, play_began, self.is_in_multiplayer_game());
        let files = level.files_of_parked();
        let units = &mut self.loading.units.0;
        units.resize_with(needs.len().max(units.len()), || None);
        let mut is_ready = true;
        let mut has_unloaded = false;
        for ((loaded, need), file) in units.iter_mut().zip(needs).zip(files) {
            let (needs, is_needed_now) = match need {
                UnitNeed::Now(needs) => (Some(needs), true),
                UnitNeed::Soon(needs) => (Some(needs), false),
                UnitNeed::Kept => (None, false),
                UnitNeed::None => {
                    has_unloaded |= loaded.take().is_some();
                    continue;
                }
            };
            if let (None, Some(needs)) = (&loaded, &needs) {
                let mut assets = self.loading.assets.new_beside();
                assets.add_files(&needs.files);
                *loaded = Some(LoadedUnit {
                    assets,
                    shapes: None,
                    values: None,
                });
            }
            let Some(loaded) = loaded else {
                continue;
            };
            match file {
                None => loaded.values = None,
                Some(file) => {
                    let values = loaded.values.get_or_insert_with(|| read_values(file));
                    is_ready &= values.get().is_some() || !is_needed_now;
                }
            }
            let is_loaded = loaded.assets.update();
            is_ready &= is_loaded || !is_needed_now;
            if let (true, None, Some(needs)) = (is_loaded, &loaded.shapes, needs) {
                loaded.shapes = Some(make_shapes(&self.world, &self.assets, &needs));
            }
        }
        if has_unloaded {
            sections::time("streaming.unload_assets", || self.assets.unload_unused());
        }
        is_ready
    }

    /// No tick runs before the files of what comes near are there: a slow disk makes the game wait, not play otherwise.
    /// What is needed changes with the ticks, so one look after each is enough.
    pub(super) fn waits_for_level(&mut self, span: FrameSpan) -> bool {
        let now = (self.scene.generation, self.simulation.tick);
        if !self.waits_for_assets(span) || self.loading.level_ready_at == Some(now) {
            return false;
        }
        let is_ready = sections::time("streaming.load_ahead", || self.load_level_ahead());
        self.loading.level_ready_at = is_ready.then_some(now);
        !is_ready
    }
}
