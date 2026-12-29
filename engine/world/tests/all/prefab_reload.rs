use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::math::{Vec4, WorldPosition};
use plana_world::components::{ChildOf, MaterialOverride, Mesh, Name, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::{PendingSpawn, SpawnOptions};

use crate::{Content, fails, id_of, parse, prefab_path, uuid};

const LAMP: &str = "5b0f7a3c-1d2e-4f60-8a91-0c3d5e7f9b24";
const SHADE: &str = "6c1a8b4d-2e3f-4a71-9b02-1d4e6f8a0c35";
const SWITCH: &str = "7d2b9c5e-3f4a-4b82-8c13-2e5f7a9b1d46";
const OTHER: &str = "8e3cad6f-4a5b-4c93-9d24-3f6a8b0c2e57";

fn shade(name: &str, mesh: &str) -> String {
    format!(
        r#"{{"uuid": "{SHADE}", "name": "{name}", "components": {{
            "Transform": {{"position": [0.0, 1.0, 0.0]}}, "ChildOf": {{"parent": "{LAMP}"}}, "Mesh": {mesh}}}}}"#
    )
}
fn lamp(root_components: &str, others: &[String]) -> Json {
    let root = format!(r#"{{"uuid": "{LAMP}", "name": "Lamp", "components": {root_components}}}"#);
    let entities = [&[root], others].concat().join(",");
    parse(&format!(
        r#"{{"schema_version": 5, "entities": [{entities}]}}"#
    ))
}
const BALL: &str =
    r#"{"Transform": {}, "Mesh": {"mesh_asset_path": "engine://primitives/sphere"}}"#;
fn first_version() -> Json {
    let mesh = r#"{"mesh_asset_path": "engine://primitives/box", "cast_shadows": false}"#;
    lamp(BALL, &[shade("Shade", mesh)])
}
fn switch(parent: &str) -> String {
    format!(
        r#"{{"uuid": "{SWITCH}", "name": "Switch", "components": {{
            "Transform": {{"position": [0.2, 0.5, 0.0]}}, "ChildOf": {{"parent": "{parent}"}}}}}}"#
    )
}

fn lamps() -> Content {
    Content::new(&[("lamp", &first_version())])
}
fn spawn(content: &mut Content, root: &str, name: &str, x: f64) -> EntityId {
    let mut options = SpawnOptions::at(WorldPosition::new(x, 0.0, 0.0));
    options.name = name.to_owned();
    let spawn = PendingSpawn {
        prefab: prefab_path("lamp"),
        root: uuid(root),
        options,
    };
    content.world.spawn_prefab_now(spawn).unwrap();
    content.find(root).unwrap()
}
fn part(content: &mut Content, root: EntityId, local: &str) -> Option<EntityId> {
    let template = content.world.load_prefab(&prefab_path("lamp")).unwrap();
    let id = template.instance_uuid(id_of(&content.world, root), uuid(local));
    content.world.entities().find_by_uuid(id)
}

#[test]
fn only_what_the_file_changed_is_patched_in_every_instance() {
    let mut content = lamps();
    let path = prefab_path("lamp");
    let first = spawn(&mut content, LAMP, "LampA", 1.0);
    let second = spawn(&mut content, OTHER, "LampB", 5.0);
    let first_shade = part(&mut content, first, SHADE).unwrap();
    let tint = Vec4::new(0.2, 0.4, 0.6, 1.0);
    content.world.insert(
        first_shade,
        MaterialOverride {
            tint_color: tint,
            ..MaterialOverride::default()
        },
    );

    let boxed = r#"{"mesh_asset_path": "engine://primitives/box"}"#;
    let root = format!(r#"{{"Transform": {{"position": [9.0, 9.0, 9.0]}}, "Mesh": {boxed}}}"#);
    let version_2 = lamp(&root, &[shade("Glass", boxed), switch(LAMP)]);
    content.world.reload_prefab(&path, &version_2).unwrap();
    for root in [first, second] {
        let new_shade = part(&mut content, root, SHADE).unwrap();
        let new_switch = part(&mut content, root, SWITCH).unwrap();
        let world = &content.world;
        assert_eq!(
            world.expect::<Mesh>(root).mesh_asset_path.as_deref(),
            Some("engine://primitives/box")
        );
        assert_eq!(world.expect::<Name>(new_shade).name, "Glass");
        assert!(world.expect::<Mesh>(new_shade).cast_shadows);
        assert_eq!(
            world.expect::<ChildOf>(new_switch).parent.unwrap().id,
            id_of(world, root)
        );
    }
    let world = &content.world;
    assert_eq!(world.expect::<Transform>(first).position.x, 1.0);
    assert_eq!(world.expect::<Transform>(second).position.x, 5.0);
    assert_eq!(world.name_of(second), "LampB");
    assert_eq!(
        world.expect::<MaterialOverride>(first_shade).tint_color,
        tint
    );
    assert_eq!(world.entities().count(), 6);

    let version_3 = lamp(
        r#"{"Transform": {"position": [9.0, 9.0, 9.0]}}"#,
        &[shade("Glass", boxed)],
    );
    content.world.reload_prefab(&path, &version_3).unwrap();
    assert_eq!(content.world.entities().count(), 4);
    assert!(!content.world.has::<Mesh>(first));
    let template = content.world.load_prefab(&path).unwrap();
    let switch = template.instance_uuid(id_of(&content.world, second), uuid(SWITCH));
    assert!(content.world.entities().find_by_uuid(switch).is_none());
}

#[test]
fn a_part_that_gameplay_removed_is_not_brought_back() {
    let mut content = lamps();
    let root = spawn(&mut content, LAMP, "LampA", 0.0);
    let gone = part(&mut content, root, SHADE).unwrap();
    content.world.despawn(gone);
    let version_2 = lamp(BALL, &[shade("Glass", "{}"), switch(SHADE)]);
    content
        .world
        .reload_prefab(&prefab_path("lamp"), &version_2)
        .unwrap();
    assert_eq!(content.world.entities().count(), 1);
}

#[test]
fn a_file_that_fails_the_checks_changes_nothing() {
    let mut content = lamps();
    let root = spawn(&mut content, LAMP, "LampA", 0.0);
    let path = prefab_path("lamp");
    let broken = lamp(BALL, &[shade("Shade", r#"{"no_such_field": 1}"#)]);
    fails(
        content.world.reload_prefab(&path, &broken),
        ErrorCode::InvalidData,
        "no_such_field",
    );
    let shade_now = part(&mut content, root, SHADE).unwrap();
    let mesh = content.world.expect::<Mesh>(shade_now);
    assert_eq!(
        mesh.mesh_asset_path.as_deref(),
        Some("engine://primitives/box")
    );

    let moved = parse(&first_version().to_compact_text().replace(LAMP, OTHER));
    fails(
        content.world.reload_prefab(&path, &moved),
        ErrorCode::Refused,
        "root uuid changed",
    );
}

#[test]
fn a_reload_leaves_away_a_component_that_the_game_removed() {
    let mut content = lamps();
    let root = spawn(&mut content, OTHER, "Lamp", 0.0);
    let shade_part = part(&mut content, root, SHADE).unwrap();
    content.world.remove::<Mesh>(shade_part);
    let mesh = r#"{"mesh_asset_path": "engine://primitives/sphere", "cast_shadows": false}"#;
    let changed = lamp(BALL, &[shade("Shade", mesh)]);
    (content.world.reload_prefab(&prefab_path("lamp"), &changed)).unwrap();
    // Made again from the changed field alone, it would cast a shadow, which neither file says.
    assert!(content.world.get::<Mesh>(shade_part).is_none());
}
