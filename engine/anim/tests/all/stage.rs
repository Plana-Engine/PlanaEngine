//! Characters in a World whose Animation stage runs as in a game.

use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::{Arc, LazyLock};

use plana_anim::components::{AnimationGraphPlayer, Animator, SkinnedMesh};
use plana_anim::engine::AnimationEngine;
use plana_anim::graph::AnimationGraph;
use plana_anim::runtime::{AnimationCacheRuntime, AnimatorRuntime};
use plana_anim::shown_pose::ShownPoses;
use plana_asset::asset_manager::AssetManager;
use plana_asset::humanoid::{Avatar, BoneId};
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_core::asset_path::{AnimationGraphPath, AvatarPath, SkeletonPath};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::{Mat4, Vec3};
use plana_core::string_id::StringId;
use plana_platform::files::Files;
use plana_world::components::{ANIMATION_WRITE, Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::World;
use plana_world::world_systems::add_world_systems;

use crate::TICK_SEC;

pub const HUMAN: &str = "engine://models/mpfb2_human/mpfb2_human.glb";
pub const VROID: &str = "engine://models/vroid_sample_a/vroid_sample_a.vrm";
pub const BLEND_SPACE_GRAPH: &str = "engine://animation_graphs/humanoid_blend_space.animgraph.json";

fn content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content")
}

/// The characters of the engine's content, cooked. Later runs use the files again.
static COOKED: LazyLock<PathBuf> = LazyLock::new(|| {
    let folder = Path::new(env!("CARGO_TARGET_TMPDIR")).join("characters");
    for model in [HUMAN, VROID] {
        let options = GltfCookOptions {
            key: model.to_owned(),
            ..GltfCookOptions::default()
        };
        let file = content().join(model.trim_start_matches("engine://"));
        cook_gltf_file(&file, &folder.join("cooked"), &options).unwrap();
    }
    folder
});

fn merge(target: &mut Json, patch: &Json) {
    for (key, value) in patch.members() {
        if value.is_object() {
            merge(target.entry_object(key), value);
        } else {
            target.set(key, value.clone());
        }
    }
}

pub struct ContentFiles;

impl Files for ContentFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let inside = path.trim_start_matches("engine://");
        let folder = if inside.starts_with("cooked/") {
            COOKED.clone()
        } else {
            content()
        };
        std::fs::read(folder.join(inside))
            .map_err(|error| Error::new(ErrorCode::NotFound, format!("{path}: {error}")))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("no content is written")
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
    /// With the characters of the engine.
    pub fn new() -> Self {
        let stage = Self::without_content();
        stage
            .assets
            .load_manifest("cooked/asset_manifest.json")
            .unwrap();
        stage
    }

    pub fn without_content() -> Self {
        let mut world = World::default();
        plana_anim::register_types(&mut world);
        let assets = Arc::new(AssetManager::new(Arc::new(ContentFiles)));
        world.set_service(AnimationEngine::new(assets.clone(), Rc::new(ContentFiles)));
        let mut systems = Scheduler::default();
        add_world_systems(&mut systems);
        plana_anim::add_systems(&mut systems);
        systems.build().unwrap();
        Self {
            world,
            assets,
            systems,
        }
    }

    /// No step holds the world as a person does who edits it.
    pub fn tick(&mut self, delta_sec: f32) {
        self.world.set_resource(FixedTime {
            delta_sec,
            deterministic: true,
            pause: if delta_sec > 0.0 {
                TimePause::None
            } else {
                TimePause::ByTools
            },
            ..FixedTime::default()
        });
        for stage in [SystemStage::Physics, SystemStage::Animation] {
            self.systems.run_stage(stage, &mut self.world).unwrap();
        }
    }
    pub fn ticks(&mut self, count: usize) {
        for _ in 0..count {
            self.tick(TICK_SEC);
        }
    }

    pub fn spawn_mesh(&mut self, name: &str, skeleton: &str, avatar: &str) -> EntityId {
        let entity = self.world.spawn(name);
        self.world.insert(entity, Transform::default());
        self.world.insert(entity, Mesh::default());
        self.world.insert(
            entity,
            SkinnedMesh {
                skeleton_asset_path: SkeletonPath::from_text(skeleton),
                avatar_asset_path: AvatarPath::from_text(avatar),
            },
        );
        entity
    }
    pub fn spawn_animated(&mut self, name: &str, model: &str) -> EntityId {
        let entity = self.spawn_mesh(
            name,
            &format!("{model}/skeleton"),
            &format!("{model}/avatar"),
        );
        self.world.insert(entity, Animator::default());
        entity
    }
    pub fn spawn_with_graph(&mut self, name: &str, model: &str, graph: &str) -> EntityId {
        let entity = self.spawn_animated(name, model);
        let player = AnimationGraphPlayer {
            graph: AnimationGraphPath::from_text(graph),
            ..AnimationGraphPlayer::default()
        };
        self.world.insert(entity, player);
        entity
    }

    pub fn engine(&mut self) -> &mut AnimationEngine {
        self.world.service_mut().unwrap()
    }
    /// As when new assets arrive: everything that can be made again is dropped.
    pub fn drop_caches(&mut self) {
        self.engine().drop_shared_caches();
        let entities = self.world.entities().all();
        for entity in entities {
            if self.world.has::<AnimationCacheRuntime>(entity) {
                let empty = AnimationCacheRuntime::default();
                self.world.insert_with(&ANIMATION_WRITE, entity, empty);
            }
        }
    }
    pub fn graph(&mut self, path: &str) -> Arc<AnimationGraph> {
        self.engine()
            .graphs
            .get_or_load(path, &ContentFiles)
            .unwrap()
    }
    /// Changes some values of a graph file, for this world alone.
    pub fn patch_graph(&mut self, path: &str, patch: &Json) {
        let mut graph = ContentFiles.read_json(path).unwrap();
        merge(&mut graph, patch);
        self.engine().graphs.set_json(path, &graph).unwrap();
    }

    pub fn model_matrices(&self, entity: EntityId) -> &[Mat4] {
        let shown = ShownPoses::of(&self.world).model_matrices(entity);
        assert!(!shown.is_empty(), "{entity:?} shows no pose");
        shown
    }
    pub fn avatar(&self, entity: EntityId) -> &Avatar {
        ShownPoses::of(&self.world).avatar(entity).unwrap()
    }
    pub fn bone_matrix(&self, entity: EntityId, bone: BoneId) -> Mat4 {
        let joint = self.avatar(entity).bone(bone).joint_index.unwrap();
        self.model_matrices(entity)[joint as usize]
    }
    /// In the model space of the entity.
    pub fn bone_position(&self, entity: EntityId, bone: BoneId) -> Vec3 {
        self.bone_matrix(entity, bone).0[3].xyz()
    }
    pub fn run(&self, entity: EntityId) -> &AnimatorRuntime {
        self.world.expect(entity)
    }
    pub fn action(&self, entity: EntityId) -> StringId {
        self.run(entity).action_state_name
    }

    /// All distances between the joints of two characters added up.
    pub fn pose_distance_m(&self, a: EntityId, b: EntityId) -> f32 {
        let (a, b) = (self.model_matrices(a), self.model_matrices(b));
        assert_eq!(a.len(), b.len());
        let distances = a.iter().zip(b);
        distances
            .map(|(a, b)| (a.0[3].xyz() - b.0[3].xyz()).length())
            .sum()
    }
}
