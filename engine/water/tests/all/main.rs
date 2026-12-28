//! Tests of the waters of a small world with physics, ticked by hand.

mod contacts;
mod rivers;
mod sea_waves;
mod shore_waves;
mod waters;

use std::path::PathBuf;
use std::rc::Rc;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_cooker::app;
use plana_cooker::glb_writer::GlbWriter;
use plana_core::error::{Error, Result};
use plana_core::files::Files;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_physics::character::{CharacterMoveInput, CharacterMovement};
use plana_physics::components::{Collider, ColliderShapeKind, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::ragdoll::{Ragdoll, RagdollStart};
use plana_water::add_water;
use plana_water::components::StillWater;
use plana_water::water_at::{WaterInfo, Waters};
use plana_world::components::{CameraRuntime, Transform};
use plana_world::entity::EntityId;
use plana_world::pool::{Component, Open};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;
use plana_world::world_systems::{ActiveCamera, add_world_systems};
use tempfile::TempDir;

/// The game's content.
struct ContentFolder(TempDir);

impl ContentFolder {
    fn new() -> Self {
        Self(tempfile::tempdir().unwrap())
    }

    fn cook(&self, name: &str, bytes: impl AsRef<[u8]>, key: &str) {
        let file = self.0.path().join(name);
        std::fs::write(&file, bytes).unwrap();
        let cooked = self.0.path().join("cooked");
        let args = [
            "--input",
            file.to_str().unwrap(),
            "--output",
            cooked.to_str().unwrap(),
            "--prefix",
            key,
        ];
        assert_eq!(app::run(&args.map(ToOwned::to_owned)), 0, "{name}");
    }
}

struct FolderFiles(PathBuf);

impl Files for FolderFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let inside = path.split_once("://").map_or(path, |(_, inside)| inside);
        std::fs::read(self.0.join(inside)).map_err(|error| Error::not_found(error.to_string()))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("nothing is written")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

/// A world with physics and water, ticked by hand.
struct Game {
    world: World,
    systems: Scheduler,
}

impl Game {
    fn new() -> Self {
        Self::with_assets(Rc::new(FolderFiles(PathBuf::new())), {
            AssetManager::new(Arc::new(FolderFiles(PathBuf::new())))
        })
    }

    fn with_content(content: &ContentFolder) -> Self {
        let files = || FolderFiles(content.0.path().to_owned());
        let assets = AssetManager::new(Arc::new(files()));
        assets.load_manifest("cooked/asset_manifest.json").unwrap();
        Self::with_assets(Rc::new(files()), assets)
    }

    fn with_assets(files: Rc<dyn Files>, assets: AssetManager) -> Self {
        let mut world = World::new(1);
        let mut systems = Scheduler::default();
        let assets = Arc::new(assets);
        world.set_resource(FixedTime::default());
        world.set_resource(ActiveCamera::default());
        world.register::<CameraRuntime>();
        add_world_systems(&mut systems);
        PhysicsWorld::new(Some(assets.clone())).add_to(&mut world, &mut systems);
        add_water(&mut world, &mut systems, files, assets);
        Self { world, systems }
    }

    fn tick(&mut self, ticks: usize) {
        for _ in 0..ticks {
            self.world.clear_messages();
            for stage in [
                SystemStage::Input,
                SystemStage::PrePhysics,
                SystemStage::Physics,
                SystemStage::PostPhysics,
                SystemStage::Gameplay,
                SystemStage::Animation,
            ] {
                self.systems.run_stage(stage, &mut self.world).unwrap();
            }
            let mut time = self.world.resource::<FixedTime>().unwrap().clone();
            time.tick += 1;
            time.game_sec += time.game_delta_sec();
            self.world.set_resource(time);
        }
    }

    fn spawn<T: Component<Key = Open>>(
        &mut self,
        name: &str,
        at: [f64; 3],
        component: T,
    ) -> EntityId {
        let entity = self.world.spawn(name);
        let [x, y, z] = at;
        self.world.insert(entity, Transform::at(x, y, z));
        self.world.insert(entity, component);
        entity
    }

    /// Reaches 4 m along X and 2 m along Z to both sides.
    fn spawn_pool(&mut self, at: [f64; 3], depth_m: f32) -> EntityId {
        let water = StillWater {
            half_extents_xz_m: Vec2::new(4.0, 2.0),
            depth_m,
        };
        self.spawn("Pool", at, water)
    }

    fn spawn_body(&mut self, at: [f64; 3], collider: Collider, mass_kg: f32) -> EntityId {
        let entity = self.spawn("Body", at, collider);
        let body = RigidBody {
            mass_kg,
            ..RigidBody::default()
        };
        self.world.insert(entity, body);
        entity
    }

    /// A box of 1 m: 1000 kg weighs as much as the water it takes the place of.
    fn spawn_box(&mut self, at: [f64; 3], mass_kg: f32) -> EntityId {
        self.spawn_body(at, Collider::default(), mass_kg)
    }

    fn spawn_ball(&mut self, at: [f64; 3], mass_kg: f32) -> EntityId {
        let collider = Collider {
            shape: ColliderShapeKind::Sphere,
            radius_m: 0.25,
            ..Collider::default()
        };
        self.spawn_body(at, collider, mass_kg)
    }

    fn spawn_floor(&mut self) {
        let collider = Collider {
            half_extents_m: Vec3::new(100.0, 0.5, 100.0),
            ..Collider::default()
        };
        self.spawn("Floor", [0.0, -0.5, 0.0], collider);
    }

    fn spawn_character(&mut self, at: [f64; 3]) -> EntityId {
        let entity = self.spawn("Character", at, CharacterMovement::default());
        self.world.insert(entity, CharacterMoveInput::default());
        let ragdoll = Ragdoll {
            auto_recover_when_settled: false,
            ..Ragdoll::default()
        };
        self.world.insert(entity, ragdoll);
        entity
    }

    fn let_fall(&mut self, character: EntityId) {
        let transform = self.world.expect::<Transform>(character).clone();
        let ragdoll = self.world.expect::<Ragdoll>(character).clone();
        let physics = self.world.resource_mut::<PhysicsWorld>().unwrap();
        physics.start_ragdoll(&RagdollStart {
            entity: character,
            transform: &transform,
            ragdoll: &ragdoll,
            avatar: None,
            model_matrices: &[],
            velocity_mps: Vec3::ZERO,
            impulse_ns: Vec3::ZERO,
        });
    }

    fn physics(&self) -> &PhysicsWorld {
        self.world.resource().unwrap()
    }
    fn position(&self, entity: EntityId) -> WorldPosition {
        self.world.expect::<Transform>(entity).position
    }
    fn find_water(&self, at: [f64; 3]) -> Option<WaterInfo> {
        Waters::of(&self.world).find(place(at))
    }
    #[track_caller]
    fn water_at(&self, position: WorldPosition) -> WaterInfo {
        let water = Waters::of(&self.world).find(position);
        water.unwrap_or_else(|| panic!("no water at {position:?}"))
    }
}

fn place([x, y, z]: [f64; 3]) -> WorldPosition {
    WorldPosition::new(x, y, z)
}

/// The corners of the two triangles of a quad.
fn quad([a, b, c, d]: [Vec3; 4]) -> [Vec3; 6] {
    [a, b, c, a, c, d]
}

/// A model of loose triangles. The cooked one faces the other way.
fn triangles_model(corners: &[Vec3]) -> Vec<u8> {
    let mut glb = GlbWriter::default();
    let values: Vec<f32> = corners.iter().flat_map(Vec3::to_array).collect();
    let positions = glb.add_floats("VEC3", corners.len(), &values);
    let primitive = json_object! {"attributes": json_object! {"POSITION": positions}};
    glb.append("meshes", json_object! {"primitives": vec![primitive]});
    glb.append("nodes", json_object! {"mesh": 0});
    glb.append("scenes", json_object! {"nodes": vec![0]});
    glb.root.set("scene", 0);
    glb.finish()
}

#[track_caller]
fn assert_near(value: f64, expected: f64, margin: f64) {
    let off = (value - expected).abs();
    assert!(off <= margin, "{value} is not {expected} within {margin}");
}
