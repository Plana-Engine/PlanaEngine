//! Engine state follows its game component: a runtime component is on an entity exactly when its `runtime_of` is.

use plana_core::asset_path::PrefabPath;
use plana_world::components::{
    Camera, DepthOfField, DepthOfFieldRuntime, Name, PreviousGlobalTransformRuntime,
    RENDER_EXTRACT_WRITE, Transform,
};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::With;
use plana_world::scene::{load_scene, scene_to_json};
use plana_world::world::World;

use crate::{Content, Mover, MoverRuntime, message, parse, patch};

const LENS: &str = r#"{"Transform": {}, "Camera": {}, "DepthOfField": {}}"#;

fn has_focus(world: &World, entity: EntityId) -> bool {
    world.has::<DepthOfFieldRuntime>(entity)
}

#[test]
fn it_comes_and_goes_with_its_game_component() {
    let mut world = World::new(1);
    let camera = world.spawn("Camera");
    world.insert(camera, DepthOfField::default());
    let focus = world
        .get_mut_with::<DepthOfFieldRuntime>(&RENDER_EXTRACT_WRITE, camera)
        .unwrap();
    focus.focus_distance_m = 7.0;
    world.insert(camera, DepthOfField::default());
    assert_eq!(
        world.expect::<DepthOfFieldRuntime>(camera).focus_distance_m,
        7.0
    );
    world.remove::<DepthOfField>(camera);
    assert!(!has_focus(&world, camera));
}

#[test]
fn registering_it_gives_it_to_every_holder() {
    let mut world = World::new(1);
    let platform = world.spawn("Platform");
    world.insert(platform, Mover::default());
    assert!(!world.has::<MoverRuntime>(platform));
    world.register_component::<MoverRuntime>();
    assert!(world.has::<MoverRuntime>(platform));
}

#[test]
fn commands_add_and_remove_it_at_the_sync_point() {
    let mut world = World::new(1);
    let camera = world.spawn("Camera");
    world.commands().insert(camera, Transform::default());
    world.commands().insert(camera, Camera::default());
    world.commands().insert(camera, DepthOfField::default());
    assert!(!has_focus(&world, camera));
    world.apply_commands();
    assert!(has_focus(&world, camera));
    world.commands().remove::<DepthOfField, _>(camera);
    world.apply_commands();
    assert!(!has_focus(&world, camera));
}

#[test]
fn edits_by_name_add_and_remove_it() {
    let mut world = World::new(1);
    let camera = world.spawn("Camera");
    patch(&mut world, camera, LENS).unwrap();
    assert!(has_focus(&world, camera));
    world
        .remove_components_by_name(camera, &["Camera".to_owned(), "DepthOfField".to_owned()])
        .unwrap();
    assert!(!world.has::<DepthOfField>(camera) && !has_focus(&world, camera));
}

#[test]
fn a_loaded_scene_has_it_and_a_saved_one_does_not() {
    let mut world = World::new(1);
    let scene = format!(
        r#"{{"SchemaVersion": 5, "Entities": [{{"Name": "Camera", "Components": {LENS}}}]}}"#
    );
    load_scene(&mut world, &parse(&scene)).unwrap();
    assert!(has_focus(&world, world.find_by_name("Camera").unwrap()));
    let saved = scene_to_json(&world);
    assert!(
        !saved
            .get("Entities")
            .at(0)
            .get("Components")
            .contains("DepthOfFieldRuntime")
    );
    let mut reloaded = World::new(1);
    load_scene(&mut reloaded, &saved).unwrap();
    assert!(has_focus(
        &reloaded,
        reloaded.find_by_name("Camera").unwrap()
    ));
}

#[test]
fn a_spawned_prefab_has_it() {
    let lens = format!(
        r#"{{"SchemaVersion": 5, "Entities": [{{"Name": "Lens", "Components": {LENS}}}]}}"#
    );
    let mut content = Content::new(&[("lens", &parse(&lens))]);
    let path = PrefabPath::new("game://prefabs/lens.prefab.json");
    let lens = content
        .world
        .commands()
        .spawn_prefab(&path, SpawnOptions::default());
    content.world.apply_commands();
    assert!(has_focus(
        &content.world,
        content.world.entities().resolve(&lens).unwrap()
    ));
}

#[test]
fn a_component_added_during_a_walk_gets_it() {
    let mut world = World::new(1);
    let other = world.spawn("Other");
    let found: Vec<_> = world
        .query_filtered::<EntityId, With<Name>>()
        .iter()
        .collect();
    found
        .into_iter()
        .for_each(|entity| world.insert(entity, DepthOfField::default()));
    assert!(has_focus(&world, other));
}

#[test]
fn a_cloned_world_pairs_the_same_components() {
    let mut source = World::new(1);
    source.register_component::<MoverRuntime>();
    let mut clone = World::new(1);
    source.register_components_in(&mut clone);
    let platform = clone.spawn("Platform");
    clone.insert(platform, Mover::default());
    assert!(clone.has::<MoverRuntime>(platform));
}

#[test]
fn the_interpolation_record_comes_and_goes_with_the_global_transform() {
    let mut world = World::new(1);
    let entity = world.spawn("Box");
    world.insert(entity, Transform::default());
    assert_eq!(
        world.expect::<PreviousGlobalTransformRuntime>(entity).tick,
        u64::MAX
    );
    world.remove::<Transform>(entity);
    assert!(!world.has::<PreviousGlobalTransformRuntime>(entity));
}

#[test]
fn a_scene_file_that_holds_a_runtime_only_component_does_not_load() {
    let scene = r#"{"SchemaVersion": 5, "Entities": [{"Name": "Made", "Components": {"RuntimeSpawned": {}}}]}"#;
    let error = message(load_scene(&mut World::new(1), &parse(scene)));
    assert!(
        error.contains("runtime-only component RuntimeSpawned")
            && error.contains("migrate_scenes.py")
    );
}
