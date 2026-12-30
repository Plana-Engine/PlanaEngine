//! A world whose frames are drawn as in a game.

use std::rc::Rc;
use std::sync::Arc;

use plana_anim::engine::AnimationEngine;
use plana_anim::runtime::SkinnedMeshRuntime;
use plana_asset::asset_manager::AssetManager;
use plana_asset::format::MANIFEST_SCHEMA_VERSION;
use plana_asset::humanoid::Avatar;
use plana_core::error::{Error, Result};
use plana_core::files::Files;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec3};
use plana_physics::physics_world::PhysicsWorld;
use plana_render::scene::{RenderScene, SceneObject};
use plana_render_extract::{FrameRequest, HistoryUse, ParticleEngine, RenderExtractor};
use plana_world::components::{
    ANIMATION_WRITE, Camera, GlobalTransform, PreviousGlobalTransformRuntime, Projection,
    RUNTIME_WRITE, Transform,
};
use plana_world::debug_draw::DebugDrawParams;
use plana_world::draw_pose::DrawnCamera;
use plana_world::entity::EntityId;
use plana_world::pool::{Component, Open};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, FrameTime};
use plana_world::world::World;
use plana_world::world_systems::{ActiveCamera, add_world_systems};

/// Names a model with a skeleton, `SKINNED_MODEL`, and a lamp that no joint moves.
pub const MANIFEST: &str = "cooked/characters.json";
pub const SKINNED_MODEL: &str = "engine://test/hero.glb";

/// Only the manifest; tests make the other assets in memory.
struct StageFiles;

impl Files for StageFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        if path != MANIFEST {
            return Err(Error::not_found(path));
        }
        let part = |mesh: &str| json_object! {"mesh": format!("{SKINNED_MODEL}/{mesh}")};
        let mut lamp = part("lamp");
        let place = Mat4::from_translation(Vec3::new(0.0, 9.0, 0.0));
        lamp.set("matrix", place.to_cols_array().to_vec());
        let model = json_object! {
            "skeleton": format!("{SKINNED_MODEL}/skeleton"),
            "nodes": vec![part("body"), part("hair"), lamp],
        };
        let manifest = json_object! {
            "schema_version": MANIFEST_SCHEMA_VERSION,
            "models": json_object! {"engine://test/hero.glb": model},
        };
        Ok(manifest.to_compact_text().into_bytes())
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("nothing is written")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

pub struct Stage {
    pub world: World,
    pub assets: Arc<AssetManager>,
    systems: Scheduler,
}

impl Stage {
    pub fn new() -> Self {
        let mut world = World::new(1);
        let mut systems = Scheduler::default();
        let assets = Arc::new(AssetManager::new(Arc::new(StageFiles)));
        world.set_resource(FixedTime::default());
        world.set_resource(FrameTime::default());
        world.set_resource(ActiveCamera::default());
        world.set_resource(DrawnCamera::default());
        world.set_resource(DebugDrawParams::default());
        add_world_systems(&mut systems);
        PhysicsWorld::new(Some(assets.clone())).add_to(&mut world, &mut systems);
        plana_water::add_water(
            &mut world,
            &mut systems,
            Rc::new(StageFiles),
            assets.clone(),
        );
        plana_physics::ground_cover::register_ground_cover(&mut world);
        plana_world::weather::register_types(&mut world);
        plana_world::weather::add_systems(&mut systems);
        plana_anim::register_types(&mut world);
        world.set_service(AnimationEngine::new(assets.clone(), Rc::new(StageFiles)));
        plana_render_extract::register_types(&mut world);
        plana_render_extract::add_systems(&mut systems);
        world.set_service(ParticleEngine::new(Rc::new(StageFiles)));
        world.set_service(RenderExtractor::new(assets.clone(), Rc::new(StageFiles)));
        systems.build().unwrap();
        Self {
            world,
            assets,
            systems,
        }
    }

    /// With a camera that looks along -Z from 6 m behind the origin.
    pub fn with_camera() -> (Self, EntityId) {
        let mut stage = Self::new();
        let camera = stage.spawn_camera([0.0, 1.0, 6.0]);
        (stage, camera)
    }

    pub fn spawn_camera(&mut self, position: [f64; 3]) -> EntityId {
        let camera = self.spawn("Camera", position, Camera::default());
        self.world.insert(camera, Projection::default());
        camera
    }

    pub fn spawn<T: Component<Key = Open>>(
        &mut self,
        name: &str,
        [x, y, z]: [f64; 3],
        component: T,
    ) -> EntityId {
        let entity = self.world.spawn(name);
        self.world.insert(entity, Transform::at(x, y, z));
        self.world.insert(entity, component);
        entity
    }

    pub fn run(&mut self, stages: &[SystemStage]) {
        for &stage in stages {
            self.systems.run_stage(stage, &mut self.world).unwrap();
        }
    }

    pub fn tick(&mut self) {
        let mut time = self.world.resource::<FixedTime>().unwrap().clone();
        self.note_poses();
        time.tick += 1;
        time.game_sec += time.game_delta_sec();
        time.scene_started = true;
        self.world.set_resource(FrameTime {
            latest_tick: time.tick,
            scene_started: true,
            ..*self.world.resource::<FrameTime>().unwrap()
        });
        self.world.set_resource(time);
        self.world.clear_messages();
        self.run(&[
            SystemStage::Input,
            SystemStage::PrePhysics,
            SystemStage::Physics,
            SystemStage::PostPhysics,
            SystemStage::Gameplay,
            SystemStage::Animation,
        ]);
    }

    /// Between two ticks a frame blends from the poses noted here, as the game loop does.
    fn note_poses(&mut self) {
        type Notes<'w> = Query<
            'w,
            (
                &'static GlobalTransform,
                Option<&'static SkinnedMeshRuntime>,
                &'static mut PreviousGlobalTransformRuntime,
            ),
        >;
        let mut notes = self.world.split_with::<_, Notes>(&RUNTIME_WRITE);
        for (place, skinned, note) in &mut notes {
            *note = PreviousGlobalTransformRuntime {
                position: place.position,
                rotation: place.rotation,
                scale: place.scale,
                teleport_serial: place.teleport_serial,
                is_recorded: true,
                skinning_matrices: skinned
                    .map(|skinned| skinned.skinning_matrices.clone())
                    .unwrap_or_default(),
                ..PreviousGlobalTransformRuntime::default()
            };
        }
    }

    /// The scene of a frame at `alpha` between the last two ticks.
    pub fn draw_with(&mut self, alpha: f64, request: FrameRequest) -> RenderScene {
        let time = *self.world.resource::<FrameTime>().unwrap();
        self.world.set_resource(FrameTime {
            frame: time.frame + 1,
            delta_sec: 1.0 / 60.0,
            interpolation_alpha: alpha,
            ..time
        });
        self.run(&[SystemStage::FrameUpdate]);
        let active = self.world.resource::<ActiveCamera>().unwrap().entity;
        let camera = active.map_or_else(DrawnCamera::default, |entity| DrawnCamera {
            entity: Some(entity),
            pose: self.world.expect::<GlobalTransform>(entity).clone(),
            projection: self.world.expect::<Projection>(entity).clone(),
            ..DrawnCamera::default()
        });
        self.world.set_resource(camera);
        self.extractor().request(request);
        self.run(&[SystemStage::Extract]);
        self.extractor().take_scene().unwrap()
    }

    pub fn draw(&mut self) -> RenderScene {
        let request = FrameRequest {
            history: HistoryUse::Record,
            wait_for_assets: true,
            ..FrameRequest::default()
        };
        self.draw_with(1.0, request)
    }

    pub fn extractor(&mut self) -> &mut RenderExtractor {
        self.world.service_mut().unwrap()
    }

    pub fn set_pose(&mut self, entity: EntityId, avatar: Option<Avatar>, joints: &[Vec3]) {
        let mut pose = SkinnedMeshRuntime {
            avatar: avatar.map(Arc::new),
            model_matrices: joints.iter().copied().map(Mat4::from_translation).collect(),
            ..SkinnedMeshRuntime::default()
        };
        pose.skinning_matrices
            .edit()
            .clone_from(&pose.model_matrices);
        self.world.insert_with(&ANIMATION_WRITE, entity, pose);
    }
}

pub fn objects_of(scene: &RenderScene, entity: EntityId) -> Vec<&SceneObject> {
    let objects = scene.objects.iter();
    objects
        .filter(|object| object.entity_id == entity.to_bits())
        .collect()
}
