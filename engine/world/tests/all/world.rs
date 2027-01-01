use plana_core::error::{ErrorCode, Result};
use plana_core::random::RandomStream;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::{NIL_TEXT, Uuid};
use plana_world::components::{Camera, DepthOfField, Name, Projection, Tag, Transform};
use plana_world::entity::EntityId;
use plana_world::query::{Query, With, Without};
use plana_world::world::World;
use plana_world::{Component, Reflect};

use crate::{Mover, RigidBody, attach, fails, id_of, link_to, parse, patch};

#[derive(Clone, Debug, Reflect, Component)]
struct QuestMarker {
    #[field(default = 1)]
    quest_stage: i32,
    #[field(default = 5.0)]
    trigger_radius: f32,
}

#[derive(Clone, Debug, Reflect, Component)]
struct Label {
    text: String,
}

fn tag(text: &str) -> Tag {
    Tag {
        tag: text.to_owned(),
    }
}
fn with_tag(world: &World) -> Vec<EntityId> {
    world
        .query_filtered::<EntityId, With<Tag>>()
        .iter()
        .collect()
}

#[test]
fn the_pools_of_an_entity_follow_it_in_name_order() {
    let mut world = World::new(1);
    let entity = world.spawn("subject");
    world.insert(entity, Transform::default());
    world.insert(entity, tag("mark"));
    let other = world.spawn("other");
    world.insert(other, Camera::default());
    let names = |world: &World, entity| -> Vec<_> {
        world
            .pools_of(entity)
            .iter()
            .map(|pool| pool.info().name)
            .collect()
    };
    let found = names(&world, entity);
    assert!(found.is_sorted());
    assert!(
        ["Name", "Tag", "Transform", "GlobalTransform"]
            .iter()
            .all(|name| found.contains(name))
    );
    assert!(!found.contains(&"Camera"));
    world.remove::<Tag>(entity);
    assert!(!names(&world, entity).contains(&"Tag"));
    world.despawn(entity);
    let replacement = world.spawn("replacement");
    assert_eq!(replacement.index, entity.index);
    assert!(names(&world, entity).is_empty() && !names(&world, replacement).contains(&"Transform"));
}

#[test]
fn a_reused_slot_does_not_answer_to_its_former_occupant() {
    let mut world = World::new(0x1111);
    let handles: Vec<_> = (0..2000)
        .map(|index| {
            let entity = world.spawn(&format!("Entity_{index}"));
            world.insert(entity, Transform::at(f64::from(index), 1.0, -2.0));
            if index % 2 == 0 {
                world.insert(entity, tag("Even"));
            }
            entity
        })
        .collect();
    for &entity in handles.iter().skip(1).step_by(2) {
        world.despawn(entity);
        assert!(!world.entities().is_alive(entity) && world.get::<Transform>(entity).is_none());
    }
    assert_eq!(world.entities().count(), 1000);
    let recycled = world.spawn("RecycledSlot");
    assert_eq!(recycled.index, handles[1].index);
    assert!(recycled.generation > handles[1].generation && !world.entities().is_alive(handles[1]));
    assert_eq!(world.expect::<Tag>(handles[0]).tag, "Even");
}

#[test]
fn each_keeps_entity_order_when_the_smallest_pool_is_in_the_middle() {
    let mut world = World::new(1);
    let [first, second] = ["first", "second"].map(|name| world.spawn(name));
    let no_name = world.spawn("no name");
    world.remove::<Name>(no_name);
    let no_camera = world.spawn("no camera");
    [second, no_name, no_camera, first]
        .into_iter()
        .for_each(|entity| world.insert(entity, Label::default()));
    let more = ["extra", "another"].map(|name| world.spawn(name));
    [first, second, no_name]
        .into_iter()
        .chain(more)
        .for_each(|entity| world.insert(entity, Camera::default()));

    let mut seen = Vec::new();
    let mut labels = world.split::<Query<(EntityId, &Name, &mut Label), With<Camera>>>();
    for (entity, name, label) in &mut labels {
        label.text.clone_from(&name.name);
        seen.push(entity);
    }
    assert_eq!(seen, [first, second]);
    assert_eq!(world.expect::<Label>(no_camera).text, "");
    let labels = world.query::<(EntityId, &Camera, &Name, &Label)>();
    seen.clear();
    for (entity, _, name, label) in &labels {
        assert_eq!(label.text, name.name);
        seen.push(entity);
    }
    assert_eq!(seen, [first, second]);
    let unlabelled: Vec<_> = world
        .query_filtered::<EntityId, (With<Name>, Without<Label>)>()
        .iter()
        .collect();
    assert_eq!(unlabelled, more);
    let names = world.query::<(&Camera, Option<&Name>)>();
    assert_eq!(
        (
            names.iter().count(),
            names.iter().filter(|(_, name)| name.is_none()).count()
        ),
        (5, 1)
    );
    assert!(labels.contains(first) && labels.get(no_camera).is_none());
    assert!(
        world.query::<(&Name, &Mover)>().is_empty(),
        "no Mover is registered"
    );
}

#[test]
fn find_returns_the_first_match() {
    let mut world = World::new(1);
    let tagged: Vec<_> = (0..4)
        .map(|index| {
            let entity = world.spawn("");
            world.insert(entity, tag(if index % 2 == 0 { "Even" } else { "Odd" }));
            entity
        })
        .collect();
    let tagged_as = |wanted: &str| {
        let mut tags = world.query::<(EntityId, &Tag)>().into_iter();
        tags.find(|(_, tag)| tag.tag == wanted)
            .map(|(entity, _)| entity)
    };
    assert_eq!(tagged_as("Odd"), Some(tagged[1]));
    assert_eq!(tagged_as("None"), None);
    assert!(world.query::<&Transform>().first().is_none());
    world.get_mut::<Tag>(tagged[1]).unwrap().tag = "Changed".to_owned();
    assert_eq!(world.expect::<Tag>(tagged[1]).tag, "Changed");
}

#[test]
fn despawn_takes_the_children_along() {
    for by_command in [false, true] {
        let mut world = World::new(1);
        let [root, child, grandchild, sibling, other_root, other_child] = [
            "Root",
            "Child",
            "Grandchild",
            "Sibling",
            "OtherRoot",
            "OtherChild",
        ]
        .map(|name| world.spawn(name));
        for (entity, parent) in [
            (child, root),
            (grandchild, child),
            (sibling, root),
            (other_child, other_root),
        ] {
            attach(&mut world, entity, parent);
        }
        let subtree = world.with_descendants(&[root]);
        assert_eq!(subtree, [root, child, sibling, grandchild]);
        if by_command {
            world.commands().despawn(root);
            world.commands().despawn(grandchild);
            world.apply_commands();
        } else {
            world.despawn(child);
            assert!(!world.entities().is_alive(grandchild) && world.entities().is_alive(sibling));
            world.despawn(root);
            world.despawn(root);
        }
        assert!(
            subtree
                .iter()
                .all(|&entity| !world.entities().is_alive(entity))
        );
        assert_eq!(world.entities().all(), [other_root, other_child]);
    }
}

#[test]
fn pools_are_found_by_type_in_each_world() {
    let mut source = World::new(1);
    let mut target = World::new(1);
    source.register_component::<QuestMarker>();
    source.register_component::<RigidBody>();
    target.register_component::<RigidBody>();
    assert!(target.pool_by_name("QuestMarker").is_none());
    source.register_components_in(&mut target);
    let entity = target.spawn("");
    target.insert(
        entity,
        QuestMarker {
            quest_stage: 7,
            ..QuestMarker::default()
        },
    );
    assert_eq!(target.expect::<QuestMarker>(entity).quest_stage, 7);
    assert!(target.pool_by_name("QuestMarker").unwrap().contains(entity));
    assert!(source.query::<&QuestMarker>().is_empty());
}

#[test]
fn a_link_to_nothing_is_the_nil_uuid_in_files() {
    let mut world = World::new(1);
    let camera = world.spawn("Camera");
    let hero = world.spawn("Hero");
    let link = Some(link_to(&world, hero));
    for none in [format!("\"{NIL_TEXT}\""), "null".to_owned()] {
        world.insert(camera, Camera::default());
        world.insert(camera, Transform::default());
        world.insert(
            camera,
            DepthOfField {
                focus_target: link,
                ..DepthOfField::default()
            },
        );
        let fields = format!(r#"{{"DepthOfField": {{"focus_target": {none}}}}}"#);
        patch(&mut world, camera, &fields).unwrap();
        assert!(world.expect::<DepthOfField>(camera).focus_target.is_none());
        let saved = world.entity_to_json(camera, FieldFilter::Saved);
        let depth_of_field = &saved["components"]["DepthOfField"];
        assert_eq!(depth_of_field.str_or("focus_target", ""), NIL_TEXT);
    }
}

#[test]
fn clear_makes_old_ids_invalid() {
    let mut world = World::new(0x999);
    let first = world.spawn("Hero");
    assert_eq!((first.index, first.generation.get()), (0, 1));
    world.clear();
    let again = world.spawn("HeroAfterClear");
    assert_eq!((again.index, again.generation.get()), (0, 2));
    assert!(!world.entities().is_alive(first));
}

#[test]
fn a_patch_with_an_unknown_component_changes_nothing() {
    let mut world = World::new(1);
    world.register_component::<QuestMarker>();
    let hero = world.spawn("Hero");
    world.insert(
        hero,
        QuestMarker {
            quest_stage: 3,
            trigger_radius: 12.5,
        },
    );
    let edit = r#"{"QuestMarker": {"quest_stage": 99}, "NonExistentComponent": {"foo": 1}}"#;
    fails(
        patch(&mut world, hero, edit),
        ErrorCode::NotFound,
        "NonExistentComponent",
    );
    assert_eq!(world.expect::<QuestMarker>(hero).quest_stage, 3);
    let names = ["QuestMarker".to_owned(), "UnknownComponent".to_owned()];
    fails(
        world.remove_components_by_name(hero, &names),
        ErrorCode::NotFound,
        "UnknownComponent",
    );
    assert!(world.has::<QuestMarker>(hero));
}

#[test]
fn a_uuid_in_use_is_refused() {
    let mut world = World::new(1);
    let id = Uuid::from_seed(91, 1);
    let entity = world.spawn_with_uuid("Crate", id).unwrap();
    assert!(world.spawn_with_uuid("Imposter", id).is_none());
    assert!(world.spawn_with_uuid("Zero", Uuid::NIL).is_none());
    assert_eq!(
        (world.entities().count(), world.name_of(entity)),
        (1, "Crate")
    );
    world.despawn(entity);
    assert!(world.spawn_with_uuid("Crate", id).is_some());
}

#[test]
fn seeded_uuids_repeat_per_seed_and_differ_per_machine() {
    let seed = 0x5EED;
    let mut world = World::new(seed);
    let next = |world: &mut World| {
        let entity = world.spawn("");
        id_of(world, entity)
    };
    let first = next(&mut world);
    let second = next(&mut world);
    assert_eq!(world.uuid_counter(), 2);
    assert_eq!(first, Uuid::from_seed(seed, 1));
    let mut client = World::new(seed);
    client.set_local_peer(2);
    let of_client = next(&mut client);
    assert!(of_client != first && of_client != second);
    world.clear();
    assert_eq!(next(&mut world), Uuid::from_seed(seed, 3));
    world.set_uuid_counter(u64::MAX);
    assert_eq!(next(&mut world), Uuid::from_seed(seed, 0));
    let random = Uuid::new_random();
    assert_ne!(random, Uuid::new_random());
    assert_eq!(((random.high >> 12) & 0xF, random.low >> 62), (4, 2));
}

#[test]
fn a_link_saves_the_uuid_and_finds_the_entity_again() {
    let mut world = World::new(1);
    let id = Uuid::from_seed(77, 1);
    let player = world.spawn_with_uuid("Player", id).unwrap();
    let camera = world.spawn("Camera");
    let link = link_to(&world, player);
    assert_eq!((link.id, link.entity), (id, Some(player)));
    world.despawn(player);
    assert_eq!(world.entities().resolve(&link), None);
    let reloaded = world.spawn_with_uuid("Player", id).unwrap();
    assert_eq!(world.entities().resolve(&link), Some(reloaded));

    world.insert(
        camera,
        DepthOfField {
            focus_target: Some(link),
            ..DepthOfField::default()
        },
    );
    let saved = world.entity_to_json(camera, FieldFilter::Saved);
    assert_eq!(
        saved["components"]["DepthOfField"].str_or("focus_target", ""),
        id.to_string()
    );
    let other = Uuid::from_seed(77, 2);
    world.insert(camera, Camera::default());
    world.insert(camera, Transform::default());
    patch(
        &mut world,
        camera,
        &format!(r#"{{"DepthOfField": {{"focus_target": "{other}"}}}}"#),
    )
    .unwrap();
    let patched = world.expect::<DepthOfField>(camera).focus_target.unwrap();
    assert!(patched.id == other && patched.entity.is_none());
}

/// Empty when no rule is broken.
fn rule_errors(checked: Result<()>) -> String {
    checked
        .err()
        .map_or_else(String::new, |error| error.message)
}

#[test]
fn edits_that_leave_a_required_component_missing_are_refused() {
    let mut world = World::new(1);
    let missing = |world: &World, entity, adds: &str, removes: &[&str]| {
        let removes: Vec<_> = removes.iter().map(|name| (*name).to_owned()).collect();
        rule_errors(world.check_rules_after(entity, &parse(adds), &removes))
    };
    let lens = missing(&world, None, r#"{"Projection": {}, "Exposure": {}}"#, &[]);
    assert!(lens.contains("Projection needs Camera") && lens.contains("Exposure needs Camera"));
    let whole = r#"{"Camera": {}, "Transform": {}, "Projection": {}, "Exposure": {}}"#;
    assert_eq!(missing(&world, None, whole, &[]), "");

    let camera = world.spawn("Camera");
    world.insert(camera, Transform::default());
    world.insert(camera, Camera::default());
    assert!(missing(&world, Some(camera), "{}", &["Transform"]).contains("Camera needs Transform"));
    assert_eq!(
        missing(&world, Some(camera), "{}", &["Transform", "Camera"]),
        ""
    );

    assert_eq!(rule_errors(world.recheck_rules()), "");
    let lens = world.spawn("Lens");
    world.insert(lens, Projection::default());
    assert!(rule_errors(world.recheck_rules()).contains("Projection needs Camera"));
    assert_eq!(rule_errors(world.recheck_rules()), "");
}

#[test]
fn the_rule_check_notices_a_component_that_moved_to_another_entity() {
    let mut world = World::new(1);
    let [camera, other] = ["camera", "other"].map(|name| world.spawn(name));
    world.insert(camera, Transform::default());
    world.insert(camera, Camera::default());
    world.insert(camera, Projection::default());
    assert_eq!(rule_errors(world.recheck_rules()), "");
    world.remove::<Projection>(camera);
    world.insert(other, Projection::default());
    assert!(rule_errors(world.recheck_rules()).contains("Projection needs Camera"));
    world.insert(camera, Transform::at(1.0, 0.0, 0.0));
    assert_eq!(rule_errors(world.recheck_rules()), "");
    world.remove::<Projection>(other);
    world.insert(camera, Projection::default());
    assert_eq!(rule_errors(world.recheck_rules()), "");
}

#[test]
fn free_slots_and_queries_keep_the_order_of_entities() {
    let mut world = World::new(1);
    let original: Vec<_> = (0..8)
        .map(|_| {
            let entity = world.spawn("");
            world.insert(entity, Tag::default());
            entity
        })
        .collect();
    for index in [5, 1, 7, 0, 3] {
        world.despawn(original[index]);
    }
    for index in [0, 1, 3, 5] {
        let replacement = world.spawn("");
        assert_eq!(replacement.index, index);
        world.insert(replacement, Tag::default());
    }
    let order: Vec<_> = with_tag(&world).iter().map(|entity| entity.index).collect();
    assert_eq!(order, [0, 1, 2, 3, 4, 5, 6]);
    let first = with_tag(&world)[0];
    world.remove::<Tag>(first);
    assert_eq!(with_tag(&world)[0].index, 1);
    world.insert(first, Tag::default());
    assert_eq!(with_tag(&world)[0], first);
    world.clear();
    assert_eq!(with_tag(&world), [] as [plana_world::entity::EntityId; 0]);
    (0..8).for_each(|index| assert_eq!(world.spawn("").index, index));
}

#[test]
fn the_membership_revision_changes_only_with_the_members() {
    let mut world = World::new(1);
    let [a, b, c, d] = ["a", "b", "c", "d"].map(|name| world.spawn(name));
    [c, a, b]
        .into_iter()
        .for_each(|entity| world.insert(entity, Tag::default()));
    let members = |world: &World| world.pool_by_name("Tag").unwrap().members().revision();
    assert_eq!(with_tag(&world), [a, b, c]);
    let before = members(&world);
    world.insert(b, tag("updated"));
    assert_eq!(members(&world), before);
    world.remove::<Tag>(c);
    world.insert(d, Tag::default());
    assert_ne!(members(&world), before);
    assert_eq!(with_tag(&world), [a, b, d]);
}

#[test]
fn the_members_of_a_pool_are_the_entities_that_a_query_finds() {
    let mut world = World::new(1);
    let mut random = RandomStream::from_keys(&[9]);
    let mut entities: Vec<_> = (0..5000).map(|_| world.spawn("")).collect();
    for step in 0..20_000 {
        let place = random.next_u64() as usize % entities.len();
        let entity = entities[place];
        match random.next_u64() % 5 {
            0 | 1 => world.insert(entity, Tag::default()),
            2 | 3 => world.remove::<Tag>(entity),
            _ => {
                world.despawn(entity);
                entities[place] = world.spawn("");
            }
        }
        if step % 2000 == 1999 {
            let wanted = with_tag(&world);
            let pool = world.pool_by_name("Tag").unwrap();
            let members = pool.members();
            assert_eq!(members.iter().collect::<Vec<_>>(), wanted);
            assert_eq!((members.len(), pool.len()), (wanted.len(), wanted.len()));
            assert!(!members.is_empty() && !pool.is_empty());
        }
    }
    world.clear();
    let pool = world.pool_by_name("Tag").unwrap();
    assert!(pool.members().is_empty() && pool.is_empty());
    assert_eq!((pool.members().len(), pool.len()), (0, 0));
}

#[test]
fn a_missing_component_is_reported_with_its_entity() {
    let mut world = World::new(1);
    let hero = world.spawn("Hero");
    let gone = world.spawn("Gone");
    world.despawn(gone);
    let expected = format!("entity 'Hero' ({}) has no Transform", id_of(&world, hero));
    assert_eq!(world.describe_missing(hero, "Transform"), expected);
    assert!(
        world
            .describe_missing(gone, "Transform")
            .starts_with("Transform was asked of an entity that is gone")
    );
}

mod game_side {
    use super::*;
    #[derive(Clone, Debug, Reflect, Component)]
    pub struct QuestMarker {}
}

#[test]
#[should_panic(expected = "component name 'QuestMarker' is registered under two types")]
fn two_component_types_of_one_name_are_refused() {
    let mut world = World::new(1);
    world.register_component::<QuestMarker>();
    world.register_component::<game_side::QuestMarker>();
}

#[test]
fn an_unregistered_component_of_the_same_name_is_not_found() {
    let mut world = World::new(1);
    let entity = world.spawn("holder");
    world.insert(entity, QuestMarker::default());
    assert!(world.has::<QuestMarker>(entity) && !world.has::<game_side::QuestMarker>(entity));
}

#[test]
fn a_link_to_an_entity_of_the_scene_before_finds_nobody_in_the_next() {
    let mut world = World::new(1);
    let pet = world.spawn("Pet");
    // As a resource with `on_scene_load = Keep` holds it.
    let kept = link_to(&world, pet);
    // What `load_scene` does first.
    world.clear();
    assert_eq!(world.entities().resolve(&kept), None);
    let _bullet = world.spawn("Bullet");
    assert_eq!(world.entities().resolve(&kept), None);
}
