use plana_core::error::ErrorCode;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_world::components::{
    ANIMATION_WRITE, BoneSocket, BoneSocketRuntime, ChildOf, GlobalTransform, GlobalVisibility,
    Transform, Visibility, VisibilityMode,
};
use plana_world::entity::EntityId;
use plana_world::world::{MAX_PARENT_DEPTH, World};

use crate::{attach, fails, id_of, link_to, patch, spawn_chain};

fn global(world: &World, entity: EntityId) -> &GlobalTransform {
    world.expect(entity)
}
fn move_x(world: &mut World, entity: EntityId, x: f64) {
    world
        .get_mut::<Transform>(entity)
        .unwrap()
        .edit(|local| local.position.x = x);
}
fn show(world: &mut World, entity: EntityId, value: VisibilityMode) {
    world.insert(entity, Visibility { value });
}

#[test]
fn a_parent_is_refused_when_the_subtree_would_end_too_deep() {
    let mut world = World::new(1);
    let max = MAX_PARENT_DEPTH as usize;
    let deep = spawn_chain(&mut world, "Deep", MAX_PARENT_DEPTH);
    let branch = spawn_chain(&mut world, "Branch", 4);
    let leaf = world.spawn("Leaf");
    let deep = |place: usize| id_of(&world, deep[place]);

    world.check_parent(leaf, deep(max - 1)).unwrap();
    world.check_parent(branch[0], deep(max - 4)).unwrap();
    fails(
        world.check_parent(branch[0], deep(max - 3)),
        ErrorCode::InvalidData,
        "deepest descendant",
    );
    world.check_parent(branch[2], deep(max - 3)).unwrap();
}

#[test]
fn checking_where_an_entity_hangs_does_not_search_the_others() {
    let mut world = World::new(1);
    let parent = world.spawn("Parent");
    let children: Vec<_> = (0..100)
        .map(|_| {
            let child = world.spawn("Child");
            attach(&mut world, child, parent);
            child
        })
        .collect();
    let before = world.visited_entity_count();
    world.check_own_parent(children[0]).unwrap();
    assert_eq!(world.visited_entity_count(), before);
}

#[test]
fn a_parent_is_refused_in_a_cycle_too_deep_or_not_alive() {
    let mut world = World::new(1);
    let chain = spawn_chain(&mut world, "Chain", MAX_PARENT_DEPTH + 1);
    let leaf = world.spawn("Leaf");
    fails(
        world.check_parent(chain[0], id_of(&world, chain[2])),
        ErrorCode::InvalidData,
        "cycle",
    );
    fails(
        world.check_parent(leaf, id_of(&world, *chain.last().unwrap())),
        ErrorCode::InvalidData,
        "deeper than",
    );
    let gone = Uuid::from_name("not-spawned");
    fails(
        world.check_parent(leaf, gone),
        ErrorCode::InvalidData,
        "is not an alive entity",
    );
}

#[test]
fn transform_point_scales_turns_and_moves_and_transform_vector_skips_the_move() {
    let place = Transform {
        position: WorldPosition::new(10.0, 0.0, 0.0),
        rotation: Quat::from_axis_angle(Vec3::Y, 90_f32.to_radians()),
        scale: Vec3::splat(2.0),
        ..Transform::default()
    };
    let expected = Vec3::new(0.0, 0.0, -2.0);
    assert!((place.transform_vector(Vec3::X) - expected).length() < 1e-5);
    let offset = place
        .transform_point3(Vec3::X)
        .offset_from(place.position)
        .as_vec3();
    assert!((offset - expected).length() < 1e-5);
}

#[test]
fn a_link_finds_nothing_once_its_entity_is_gone() {
    let mut world = World::new(1);
    let entity = world.spawn("held");
    let link = link_to(&world, entity);
    assert_eq!(world.entities().resolve(&link), Some(entity));
    world.despawn(entity);
    assert_eq!(world.entities().resolve(&link), None);
}

#[test]
fn sync_sees_replacements_reparenting_and_loss_of_a_parent_transform() {
    let mut world = World::new(1);
    let [child, parent, root] = ["", "", ""].map(|name| world.spawn(name));
    world.insert(child, Transform::at(1.0, 0.0, 0.0));
    world.insert(parent, Transform::at(2.0, 0.0, 0.0));
    world.insert(root, Transform::at(3.0, 0.0, 0.0));
    attach(&mut world, child, parent);
    attach(&mut world, parent, root);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 6.0);
    world.sync_transforms();
    world.get_mut::<Transform>(root).unwrap().edit(|local| {
        local.position.x = 9.0;
        local.mark_teleported();
    });
    show(&mut world, root, VisibilityMode::Hidden);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 12.0);
    assert_eq!(global(&world, child).teleport_serial, 1);
    assert!(!world.is_shown(child));
    attach(&mut world, child, root);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 10.0);
    world.remove::<Transform>(root);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 1.0);
    assert!(world.is_shown(child));
}

#[test]
fn sync_sees_edits_while_membership_stays_the_same() {
    let mut world = World::new(1);
    let chain = spawn_chain(&mut world, "Chain", 2);
    let (parent, child) = (chain[0], chain[1]);
    world.insert(parent, Visibility::default());
    world.insert(child, BoneSocket::default());
    let set_socket = |world: &mut World, x: f32| {
        let mut socket = world
            .get_mut_with::<BoneSocketRuntime>(&ANIMATION_WRITE, child)
            .unwrap();
        socket.edit(|socket| {
            socket.found = true;
            socket.offset_m.x = x;
        });
    };
    world.sync_transforms();
    world.sync_transforms();
    move_x(&mut world, parent, 4.0);
    assert_eq!(global(&world, child).position.x, 0.0);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 4.0);
    world
        .get_mut::<Transform>(parent)
        .unwrap()
        .edit(Transform::mark_teleported);
    world.sync_transforms();
    assert_eq!(global(&world, child).teleport_serial, 1);
    show(&mut world, parent, VisibilityMode::Hidden);
    world.sync_transforms();
    assert!(!world.is_shown(child));
    set_socket(&mut world, 2.0);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 6.0);
    set_socket(&mut world, 3.0);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 7.0);
    world.remove::<BoneSocket>(child);
    world.sync_transforms();
    assert_eq!(global(&world, child).position.x, 4.0);
}

#[test]
fn moving_an_equal_parent_link_to_another_child_changes_both_poses() {
    let mut world = World::new(1);
    let chain = spawn_chain(&mut world, "Chain", 2);
    let other = world.spawn("");
    world.insert(other, Transform::default());
    move_x(&mut world, chain[0], 8.0);
    world.sync_transforms();
    assert_eq!(global(&world, chain[1]).position.x, 8.0);
    world.remove::<ChildOf>(chain[1]);
    attach(&mut world, other, chain[0]);
    world.sync_transforms();
    assert_eq!(global(&world, chain[1]).position.x, 0.0);
    assert_eq!(global(&world, other).position.x, 8.0);
}

#[test]
fn a_child_transform_is_relative_to_the_parent() {
    let mut world = World::new(1);
    let parent = world.spawn("Parent");
    world.insert(
        parent,
        Transform {
            position: WorldPosition::new(10.0, 0.0, 0.0),
            rotation: Quat::from_axis_angle(Vec3::Y, std::f32::consts::FRAC_PI_2),
            scale: Vec3::splat(2.0),
            ..Transform::default()
        },
    );
    assert_eq!(global(&world, parent).position.x, 10.0);
    let child = world.spawn("Child");
    attach(&mut world, child, parent);
    let local = Transform {
        scale: Vec3::new(0.5, 1.0, 3.0),
        ..Transform::at(0.0, 0.0, 1.0)
    };
    world.insert(child, local);
    world.sync_transforms();
    let pose = global(&world, child);
    assert!((pose.position.x - 12.0).abs() < 1e-5 && pose.position.z.abs() < 1e-5);
    assert!((pose.scale.x - 1.0).abs() < 1e-6 && (pose.scale.z - 6.0).abs() < 1e-5);
    assert!((pose.forward().dot(Vec3::new(-1.0, 0.0, 0.0)) - 1.0).abs() < 1e-5);
    world.remove::<Transform>(child);
    assert!(!world.has::<GlobalTransform>(child));
}

#[test]
fn every_entity_faces_minus_z() {
    let near = |a: Vec3, b: Vec3| (a - b).length() < 1e-4;
    let mut transform = Transform::default();
    assert!(near(transform.forward(), Vec3::new(0.0, 0.0, -1.0)));
    assert!(near(transform.right(), Vec3::new(1.0, 0.0, 0.0)));
    assert!(near(
        transform.forward().cross(transform.up()),
        transform.right()
    ));
    transform.rotation = Quat::from_axis_angle(Vec3::Y, std::f32::consts::FRAC_PI_2);
    assert!(near(transform.forward(), Vec3::new(-1.0, 0.0, 0.0)));
    assert!(near(transform.right(), Vec3::new(0.0, 0.0, -1.0)));

    transform.position = WorldPosition::new(1.0, 2.0, 3.0);
    let mut look_at = |x, y, z| {
        transform.look_at(WorldPosition::new(x, y, z), Vec3::Y);
        transform.clone()
    };
    let away = look_at(1.0, 2.0, -7.0);
    assert!(near(away.forward(), Vec3::NEG_Z) && near(away.up(), Vec3::Y));
    assert!((away.rotation.w.abs() - 1.0).abs() < 1e-5);
    let back = look_at(1.0, 2.0, 13.0);
    assert!(
        near(back.forward(), Vec3::new(0.0, 0.0, 1.0))
            && near(back.right(), Vec3::new(-1.0, 0.0, 0.0))
    );
    let up = look_at(4.0, 6.0, 3.0);
    assert!(near(up.forward(), Vec3::new(0.6, 0.8, 0.0)) && up.up().y > 0.0);
    let straight_up = look_at(1.0, 12.0, 3.0);
    assert!(straight_up.rotation.w.is_finite() && near(straight_up.forward(), Vec3::Y));
    let straight_down = look_at(1.0, -12.0, 3.0);
    assert!(
        straight_down.rotation.w.is_finite()
            && near(straight_down.forward(), Vec3::new(0.0, -1.0, 0.0))
    );
}

#[test]
fn a_hidden_parent_hides_the_children_that_inherit() {
    let mut world = World::new(1);
    let chain = spawn_chain(&mut world, "Link", 3);
    let (root, child, grandchild) = (chain[0], chain[1], chain[2]);
    let shown = world.spawn("Shown");
    world.insert(shown, Transform::default());
    attach(&mut world, shown, child);
    show(&mut world, shown, VisibilityMode::Visible);
    let shown_now =
        |world: &World| [root, child, grandchild, shown].map(|entity| world.is_shown(entity));

    world.sync_transforms();
    assert_eq!(shown_now(&world), [true; 4]);
    show(&mut world, root, VisibilityMode::Hidden);
    world.sync_transforms();
    assert_eq!(shown_now(&world), [false, false, false, true]);
    show(&mut world, child, VisibilityMode::Inherited);
    world.remove::<Visibility>(root);
    world.sync_transforms();
    assert_eq!(shown_now(&world), [true; 4]);

    let late = world.spawn("Late");
    show(&mut world, late, VisibilityMode::Hidden);
    world.insert(late, Transform::default());
    assert!(!world.is_shown(late));
    world.remove::<Transform>(late);
    assert!(!world.has::<GlobalVisibility>(late) && world.is_shown(late));
}

#[test]
fn global_visibility_is_not_saved_and_not_written_by_name() {
    let mut world = World::new(1);
    let lamp = world.spawn("Lamp");
    world.insert(lamp, Transform::default());
    show(&mut world, lamp, VisibilityMode::Hidden);
    world.sync_transforms();
    let saved = world.entity_to_json(lamp, FieldFilter::Saved);
    assert_eq!(
        saved["components"]["Visibility"].str_or("value", ""),
        "Hidden"
    );
    assert!(!saved["components"].contains("GlobalVisibility"));
    assert!(
        patch(
            &mut world,
            lamp,
            r#"{"GlobalVisibility": {"visible": true}}"#
        )
        .is_err()
    );
    assert!(!world.is_shown(lamp));
}
