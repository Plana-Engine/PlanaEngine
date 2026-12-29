//! The tests of `plana_world` as one program, which links faster than one for each file.

mod changes;
mod component_edits;
mod conventions;
mod drawing;
mod input;
mod input_actions;
mod input_bindings;
mod input_prompts;
mod player_keys;
mod prefab;
mod prefab_reload;
mod prefab_scene;
mod prefab_variant;
mod queries;
mod runtime_components;
mod scene;
mod scene_edits;
mod scheduler;
mod settings;
mod sharing;
mod snapshot;
mod system_params;
mod transforms;
mod tuning;
mod weather;
mod world;

use std::path::PathBuf;
use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::error::{ErrorCode, Result};
use plana_core::files::MemoryFiles;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::components::{ChildOf, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;
use plana_world::{Component, Reflect};

/// Stand for components of modules that are not ported.
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Transform))]
struct RigidBody {
    #[field(default = 1.0, at_least = 0.0)]
    mass_kg: f32,
}
#[derive(Clone, Debug, Reflect, Component)]
struct Mover {
    speed_mps: f32,
}
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = plana_world::components::GameplayKey, runtime_of = Mover)]
struct MoverRuntime {
    travelled_m: f32,
}

fn id(text: &str) -> StringId {
    StringId::new(text)
}
fn repository() -> PathBuf {
    PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../.."))
}
fn holding(keys: &[KeyCode]) -> InputFrame {
    let mut frame = InputFrame::default();
    keys.iter().for_each(|&key| frame.keys.down.insert(key));
    frame
}
fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).expect("valid JSON")
}
fn uuid(text: &str) -> Uuid {
    Uuid::parse(text).expect("a valid UUID")
}
fn prefab_path(name: &str) -> PrefabPath {
    PrefabPath::from_text(format!("game://prefabs/{name}.prefab.json"))
}

#[track_caller]
fn fails<T>(result: Result<T>, code: ErrorCode, text: &str) {
    let Err(error) = result else {
        panic!("should have failed with '{text}'")
    };
    assert!(
        error.message.contains(text),
        "'{}' does not contain '{text}'",
        error.message
    );
    assert_eq!(error.code, code, "{}", error.message);
}
#[track_caller]
fn message<T>(result: Result<T>) -> String {
    result.err().expect("a failure").message
}

/// A world that reads its files from memory.
struct Content {
    files: Rc<MemoryFiles>,
    world: World,
}
impl Content {
    fn new(files: &[(&str, &Json)]) -> Self {
        let mut world = World::new(1);
        let kept = Rc::new(MemoryFiles::default());
        files.iter().for_each(|(name, file)| {
            kept.set(prefab_path(name).as_str(), file.to_canonical_text());
        });
        world.register_component::<RigidBody>();
        world.prefabs.files = Some(kept.clone());
        Self { files: kept, world }
    }
    fn write(&self, name: &str, file: &Json) {
        self.files
            .set(prefab_path(name).as_str(), file.to_canonical_text());
    }
    fn find(&self, text: &str) -> Option<EntityId> {
        self.world.entities().find_by_uuid(uuid(text))
    }
}

fn child_of(world: &World, parent: EntityId) -> ChildOf {
    ChildOf {
        parent: Some(world.entities().make_ref(parent)),
    }
}
fn attach(world: &mut World, child: EntityId, parent: EntityId) {
    let link = child_of(world, parent);
    world.insert(child, link);
}
fn id_of(world: &World, entity: EntityId) -> Uuid {
    world.entities().uuid(entity).expect("a live entity")
}
fn link_to(world: &World, entity: EntityId) -> EntityRef {
    world.entities().make_ref(entity)
}
fn patch(world: &mut World, entity: EntityId, components: &str) -> Result<()> {
    world.patch_components_json(entity, &parse(components), FieldFilter::All)
}
fn spawn_chain(world: &mut World, name: &str, count: u32) -> Vec<EntityId> {
    let mut chain = Vec::new();
    for index in 0..count {
        let entity = world.spawn(&format!("{name}{index}"));
        world.insert(entity, Transform::default());
        if let Some(&parent) = chain.last() {
            attach(world, entity, parent);
        }
        chain.push(entity);
    }
    chain
}
