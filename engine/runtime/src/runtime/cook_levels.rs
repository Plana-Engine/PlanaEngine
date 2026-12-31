//! Makes ahead what only the running engine knows of a level: the meshes of its far view and where NPCs can walk.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::AtomicBool;
use std::time::Duration;

use log::warn;
use plana_ai::navigation::components::{NavigationObstacle, NavigationSurface};
use plana_ai::navigation::cooked::{CookedCount, CookedTiles};
use plana_ai::navigation::navigation_mesh::ObstacleBox;
use plana_ai::navigation::navigation_state::NavigationState;
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::hash::hash_string64;
use plana_core::scene_files::read_scene;
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::{Physics, StandingShapes};
use plana_platform::disk::{path_text, read_file, write_file_atomic};
use plana_world::components::GlobalTransform;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;

use super::Runtime;
use super::content_check::load_beside;
use super::level_files::{LEVEL_FOLDER, draft_level};
use crate::asset_cooking::CookProcess;
use crate::streaming::DividedLevel;

/// Beside the cooked assets of the engine or the game.
const NAVIGATION_FOLDER: &str = "navigation";

#[derive(Clone, Copy, Debug, Default)]
pub struct CookedLevels {
    pub far_meshes: usize,
    pub navigation: CookedCount,
}

/// A folder on the disk, whose files are named by their paths in it.
struct DiskFolder(PathBuf);
impl Files for DiskFolder {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        read_file(&self.0.join(path))
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        write_file_atomic(&self.0.join(path), text.as_bytes())
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        list_names(&self.0)
    }
    fn exists(&self, path: &str) -> bool {
        self.0.join(path).is_file()
    }
}

fn list_names(folder: &Path) -> Vec<String> {
    let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
    let names = entries.map(|entry| entry.file_name().to_string_lossy().into_owned());
    names.collect()
}

pub(super) fn folder_of_scene(scene: &str) -> String {
    format!("{:016x}", hash_string64(scene))
}

/// The baked tiles of a scene, as the game reads them.
pub(super) fn find_cooked_navigation(
    files: Arc<dyn Files + Send + Sync>,
    scene: &str,
) -> Option<CookedTiles> {
    let (alias, _) = scene.split_once("://")?;
    let folder = folder_of_scene(scene);
    let folder = format!("{alias}://cooked/{NAVIGATION_FOLDER}/{folder}/");
    Some(CookedTiles::new(files, folder))
}

fn obstacle_boxes(world: &World, level: &StandingShapes) -> Vec<ObstacleBox> {
    let obstacles = world.query::<(&NavigationObstacle, &GlobalTransform)>();
    let boxes = obstacles.iter().map(|(obstacle, place)| ObstacleBox {
        center: place.position.offset_from(level.origin).as_vec3(),
        half_extents: obstacle.half_extents_m,
    });
    boxes.collect()
}

impl Runtime {
    /// A scene as its first tick has it, but whole, and in a world of its own.
    fn open_level_beside(&self, scene: &str) -> Result<(World, DividedLevel, FarMeshOrder)> {
        let root = read_scene(&*self.files, scene)?;
        let mut world = load_beside(&self.world, &root).context(scene.to_owned())?;
        world.sync_transforms();
        let (level, order) = DividedLevel::divide(&mut world, &self.assets, scene);
        Ok((world, level, order))
    }

    /// For a play that begins with what is near.
    fn cook_level_file(
        &self,
        scene: &str,
        world: &mut World,
        level: &mut DividedLevel,
        order: &FarMeshOrder,
        folder: &Path,
    ) -> Result<()> {
        let stamp = self.stamp_level(self.stamp_scene(scene).unwrap_or(0), &world.parked_files());
        let text = Arc::new(read_scene(&*self.files, scene)?.to_canonical_text());
        level.park_everything(world);
        let draft = draft_level(
            world,
            level,
            stamp,
            text,
            world.uuid_counter(),
            &order.all_keys,
        );
        level.bring_in_where(world, |_, _| true);
        let Some(draft) = draft else {
            return Ok(());
        };
        remove_others(folder, &BTreeSet::new())?;
        let write = |file: &str, bytes: &[u8]| write_file_atomic(&folder.join(file), bytes);
        draft.write(&AtomicBool::new(false), &write)?;
        Ok(())
    }

    /// `None` for a scene in which nobody looks for a way.
    fn cook_navigation(
        &self,
        scene: &str,
        mut world: World,
        level: &DividedLevel,
        folder: &Path,
    ) -> Result<Option<CookedCount>> {
        if world.query::<&NavigationSurface>().is_empty() {
            return Ok(None);
        }
        let mut systems = Scheduler::default();
        PhysicsWorld::new(Some(self.assets.clone())).add_to(&mut world, &mut systems);
        world.set_resource(FixedTime {
            delta_sec: 0.0,
            ..FixedTime::default()
        });
        systems.run_stage(SystemStage::Physics, &mut world)?;
        let physics = Physics::of(&world).expect("it was just added");
        let shapes = physics.collect_standing_shapes(level.navigation_origin());

        let folder = folder.join(folder_of_scene(scene));
        let tiles = CookedTiles::new(Arc::new(DiskFolder(folder.clone())), String::new());
        let write = |file: &str, bytes: &[u8]| write_file_atomic(&folder.join(file), bytes);
        let cooked = tiles.cook_level(&shapes, &obstacle_boxes(&world, &shapes), &write);
        self.assets.unload_unused();
        let (count, files) = match cooked {
            Ok(cooked) => cooked,
            Err(error) if error.code == ErrorCode::Unsupported => {
                warn!(
                    "{scene}: {}; it is baked while the game runs",
                    error.message
                );
                return Ok(None);
            }
            Err(error) => return Err(error).context(scene.to_owned()),
        };
        remove_others(&folder, &files.into_iter().collect())?;
        Ok(Some(count))
    }

    /// Bakes the navigation mesh of the open scene, as its files have it, for all later loads. Only what changed since
    /// the last time takes long. Returns the folder.
    pub fn bake_navigation(&self) -> Result<(String, CookedCount)> {
        let scene = self.scene.path_or_empty();
        let is_shared = scene.starts_with("engine://") || scene.starts_with("game://");
        if !is_shared || scene.contains("://local/") {
            return Err(Error::refused(
                "navigation_bake needs a non-local engine or game scene",
            ));
        }
        let navigation = self.world.resource::<NavigationState>();
        if navigation.and_then(NavigationState::mesh).is_none() {
            bail!("navigation_bake needs a walkable NavigationSurface after sim_step");
        }
        let (alias, _) = scene.split_once("://").expect("it starts with one");
        let folder = format!("{alias}://cooked/{NAVIGATION_FOLDER}");
        let folder = self.files.resolve_mounted_write_path(&folder);
        let folder =
            folder.ok_or_else(|| Error::refused("a package has its navigation mesh already"))?;
        let (world, level, _) = self.open_level_beside(scene)?;
        let cooked = self.cook_navigation(scene, world, &level, &folder)?;
        let cooked = cooked.ok_or_else(|| {
            Error::refused("navigation_bake needs a scene with a NavigationSurface")
        })?;
        Ok((path_text(&folder.join(folder_of_scene(scene))), cooked))
    }

    /// For a package, which cannot make them itself: cooks into the folder what all scenes of the game need.
    pub fn cook_levels(&self, cooker: &Path, cooked_folder: &Path) -> Result<CookedLevels> {
        let mut total = CookedLevels::default();
        let navigation = cooked_folder.join(NAVIGATION_FOLDER);
        let level_files = cooked_folder.join(LEVEL_FOLDER);
        let (mut folders, mut level_folders) = (BTreeSet::new(), BTreeSet::new());
        for scene in self.files.list_files("game://", SCENE_SUFFIX, true) {
            let (mut world, mut level, mut order) = self.open_level_beside(&scene)?;
            if !level.begins_whole(&world) {
                let folder = level_files.join(folder_of_scene(&scene));
                level_folders.insert(folder_of_scene(&scene));
                self.cook_level_file(&scene, &mut world, &mut level, &order, &folder)?;
            }
            if !order.wanted.is_empty() {
                total.far_meshes += order.wanted.len();
                self.find_meshes_of(&mut order);
                let mut cooking = CookProcess::start_far_meshes(cooker, order, cooked_folder)?;
                let report = loop {
                    match cooking.take_report() {
                        Some(report) => break report,
                        None => std::thread::sleep(Duration::from_millis(10)),
                    }
                };
                report.context(scene.clone())?;
            }
            if let Some(count) = self.cook_navigation(&scene, world, &level, &navigation)? {
                folders.insert(folder_of_scene(&scene));
                total.navigation = total.navigation.plus(count);
            }
        }
        remove_others(&navigation, &folders)?;
        remove_others(&level_files, &level_folders)?;
        Ok(total)
    }
}

/// Leaves only these in the folder.
fn remove_others(folder: &Path, kept: &BTreeSet<String>) -> Result<()> {
    let names = list_names(folder).into_iter();
    let mut others = names.filter(|name| !kept.contains(name));
    others.try_for_each(|name| remove(&folder.join(name)))
}

fn remove(path: &Path) -> Result<()> {
    let removed = if path.is_dir() {
        std::fs::remove_dir_all(path)
    } else {
        std::fs::remove_file(path)
    };
    removed.map_err(|error| {
        let message = format!("'{}' was not deleted: {error}", path_text(path));
        Error::new(ErrorCode::IoFailed, message)
    })
}
