use plana_core::error::ErrorCode;
use plana_core::reflect::FieldFilter;
use plana_world::components::{ChildOf, GlobalTransform, Transform, Visibility};
use plana_world::pool::WritableInPlace;
use plana_world::world::World;

use crate::{RigidBody, child_of, fails, parse, patch};

const MOVE: &str = r#"{"Transform": {"position": [1.0, 2.0, 3.0]}}"#;

#[test]
fn edits_by_name_say_why_they_are_refused() {
    let mut world = World::new(1);
    let entity = world.spawn("Box");
    let gone = world.spawn("Gone");
    world.despawn(gone);
    let names = |name: &str| [name.to_owned()];

    fails(
        patch(&mut world, gone, MOVE),
        ErrorCode::NotFound,
        "not alive",
    );
    fails(
        world.check_components_json(Some(gone), &parse(MOVE), FieldFilter::All),
        ErrorCode::NotFound,
        "not alive",
    );
    fails(
        world.remove_components_by_name(gone, &names("Transform")),
        ErrorCode::NotFound,
        "not alive",
    );

    fails(
        patch(&mut world, entity, "[]"),
        ErrorCode::InvalidData,
        "must be a JSON object",
    );
    fails(
        patch(&mut world, entity, r#"{"NoSuchComponent": {}}"#),
        ErrorCode::NotFound,
        "NoSuchComponent",
    );
    fails(
        patch(&mut world, entity, r#"{"GlobalTransform": {}}"#),
        ErrorCode::Refused,
        "engine state",
    );
    fails(
        patch(&mut world, entity, r#"{"Transform": {"position": "up"}}"#),
        ErrorCode::InvalidData,
        "position",
    );
    assert!(!world.has::<Transform>(entity));

    fails(
        world.remove_components_by_name(entity, &names("NoSuchComponent")),
        ErrorCode::NotFound,
        "NoSuchComponent",
    );
    fails(
        world.remove_components_by_name(entity, &names("GlobalTransform")),
        ErrorCode::Refused,
        "engine state",
    );

    patch(&mut world, entity, MOVE).unwrap();
    patch(
        &mut world,
        entity,
        r#"{"Transform": {"position": [4.0, 5.0, 6.0]}}"#,
    )
    .unwrap();
    assert!(world.has::<Transform>(entity) && world.has::<GlobalTransform>(entity));
    world
        .remove_components_by_name(entity, &names("Transform"))
        .unwrap();
    assert!(!world.has::<Transform>(entity) && !world.has::<GlobalTransform>(entity));
}

#[test]
fn only_a_real_change_advances_the_transform_revision() {
    let mut world = World::new(1);
    let entity = world.spawn("Box");
    world.insert(entity, Transform::default());
    let revision = |world: &World| world.query::<&Transform>().revision();
    let before = revision(&world);
    world
        .get_mut::<Transform>(entity)
        .unwrap()
        .set(Transform::default());
    world.insert(entity, Transform::default());
    assert!(patch(&mut world, entity, r#"{"Transform": {"position": "up"}}"#).is_err());
    assert_eq!(revision(&world), before);

    world.sync_transforms();
    patch(&mut world, entity, MOVE).unwrap();
    patch(&mut world, entity, MOVE).unwrap();
    assert_eq!(revision(&world), before + 1);
    world.sync_transforms();
    assert_eq!(world.expect::<GlobalTransform>(entity).position.x, 1.0);
}

#[test]
fn a_refused_batch_changes_nothing() {
    let mut world = World::new(1);
    let entity = world.spawn("Box");
    let invalid =
        r#"{"Transform": {"position": [2.0, 0.0, 0.0]}, "Visibility": {"value": "invalid"}}"#;
    assert!(patch(&mut world, entity, invalid).is_err());
    assert!(!world.has::<Transform>(entity) && !world.has::<GlobalTransform>(entity));

    world.insert(entity, Transform::default());
    world.sync_transforms();
    let before = world.query::<&Transform>().revision();
    assert!(patch(&mut world, entity, invalid).is_err());
    assert!(
        patch(
            &mut world,
            entity,
            r#"{"Transform": {"position": [2.0, 0.0, 0.0]}, "unknown": {}}"#
        )
        .is_err()
    );
    assert_eq!(world.query::<&Transform>().revision(), before);
    assert_eq!(world.expect::<Transform>(entity).position.x, 0.0);
    assert!(!world.has::<Visibility>(entity));

    let valid =
        r#"{"Transform": {"position": [2.0, 0.0, 0.0]}, "Visibility": {"value": "Hidden"}}"#;
    patch(&mut world, entity, valid).unwrap();
    assert_eq!(world.query::<&Transform>().revision(), before + 1);
    world.sync_transforms();
    assert_eq!(world.expect::<GlobalTransform>(entity).position.x, 2.0);
    assert!(!world.is_shown(entity));
}

#[test]
fn only_engine_state_is_restored_as_engine_state() {
    let mut world = World::new(1);
    let entity = world.spawn("Box");
    world.insert(entity, Transform::default());
    for (name, told) in [
        ("Transform", "'Transform' is not"),
        ("Nothing", "'Nothing' is not"),
    ] {
        let state = parse(&format!(r#"{{"{name}": {{}}}}"#));
        fails(
            world.restore_engine_state_json(entity, &state),
            ErrorCode::InvalidData,
            told,
        );
    }
}

#[test]
fn commands_refuse_a_parent_that_a_scene_file_refuses() {
    let mut world = World::new(1);
    let [hand, body, a, b] = ["hand", "body", "a", "b"].map(|name| {
        let entity = world.spawn(name);
        world.insert(entity, Transform::at(10.0, 0.0, 0.0));
        entity
    });
    world.insert(body, RigidBody::default());
    let link = child_of(&world, hand);
    world.commands().insert(body, link.clone());
    // Each would be the parent of the other.
    let (to_a, to_b) = (child_of(&world, a), child_of(&world, b));
    world.commands().insert(a, to_b);
    world.commands().insert(b, to_a);
    world.apply_commands();
    assert!(!world.has::<ChildOf>(body));
    assert_eq!(world.parent_of(a), Some(b));
    assert_eq!(world.parent_of(b), None);

    // The other way round: what has a parent gets a body.
    world.commands().insert(b, link);
    world.apply_commands();
    world.commands().insert(b, RigidBody::default());
    world.apply_commands();
    assert_eq!(world.parent_of(b), Some(hand));
    assert!(!world.has::<RigidBody>(b));

    let commands = world.commands();
    commands.remove::<ChildOf, _>(b);
    commands.insert(b, RigidBody::default());
    world.apply_commands();
    assert!(world.has::<RigidBody>(b) && !world.has::<ChildOf>(b));
}

/// Compiles only while a query cannot write a parent, which nothing would check.
#[test]
fn a_query_does_not_write_a_parent() {
    struct InPlace;
    trait OneImplementation<Which> {
        fn holds() {}
    }
    impl<T> OneImplementation<()> for T {}
    impl<T: WritableInPlace> OneImplementation<InPlace> for T {}
    <ChildOf as OneImplementation<_>>::holds();
}
