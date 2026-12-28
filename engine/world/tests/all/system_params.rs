use std::cell::Cell;
use std::rc::Rc;

use plana_core::error::Result;
use plana_core::logging::capture;
use plana_core::math::WorldPosition;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_world::components::{
    Camera, DepthOfField, DepthOfFieldRuntime, Name, Projection, RENDER_EXTRACT_WRITE, Transform,
};
use plana_world::pool::Open;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, Sender, SrvMut, Taker, TickRandom};
use plana_world::world::{Commands, Request, Service, TuningOwner, World};
use plana_world::{Component, Reflect, Resource};

use crate::{Mover, RigidBody, patch};

struct Counter {
    calls: Rc<Cell<u32>>,
}
impl Service for Counter {
    const SERVICE_NAME: &'static str = "Counter";
    type Key = Open;
    type Saved = ();
    fn capture(&self) -> Result<()> {
        Ok(())
    }
    fn restore(&mut self, (): &()) -> Result<()> {
        Ok(())
    }
}

#[derive(Clone, Debug, Reflect)]
struct NudgeRequest {
    amount: i32,
}
impl Request for NudgeRequest {}

fn nudge(
    mut transforms: Query<(&Name, &mut Transform)>,
    counter: SrvMut<Counter>,
    time: Res<FixedTime>,
    mut sender: Sender<NudgeRequest>,
    random: TickRandom,
) {
    counter.calls.set(counter.calls.get() + 1);
    assert_eq!(time.tick, 7);
    for (_, mut transform) in &mut transforms {
        transform.edit(|place| place.position.y = 1.0);
    }
    sender.send(NudgeRequest { amount: 3 });
    let id = Uuid { high: 1, low: 2 };
    assert_eq!(
        random.stream(id, 0).next_u64(),
        random.stream(id, 0).next_u64()
    );
}

#[test]
fn a_system_reaches_what_its_parameters_name() {
    let mut world = World::new(1);
    let calls = Rc::new(Cell::new(0));
    world.set_service(Counter {
        calls: calls.clone(),
    });
    world.set_resource(FixedTime {
        tick: 7,
        ..FixedTime::default()
    });
    world.register_request::<NudgeRequest>();
    let mover = world.spawn("mover");
    world.insert(mover, Transform::default());
    let mut scheduler = Scheduler::default();
    scheduler.add(SystemStage::Input, nudge);
    let take = |mut taker: Taker<NudgeRequest>| assert_eq!(taker.take()[0].amount, 3);
    scheduler.add(SystemStage::Input, take).named("test.take");
    scheduler.run_stage(SystemStage::Input, &mut world).unwrap();
    assert_eq!(
        (calls.get(), world.expect::<Transform>(mover).position.y),
        (1, 1.0)
    );

    let state = scheduler.inspect();
    let entry = &state["Stages"]["Input"][0];
    assert_eq!(entry["Reads"].to_compact_text(), r#"["Name","FixedTime"]"#);
    assert_eq!(
        entry["Writes"].to_compact_text(),
        r#"["Transform","Counter"]"#
    );
}

#[test]
fn engine_state_is_written_by_a_system_with_the_key() {
    let mut world = World::new(1);
    let camera = world.spawn("camera");
    world.insert(
        camera,
        DepthOfField {
            focus_distance_m: 5.0,
            ..DepthOfField::default()
        },
    );
    let focus = |mut lenses: Query<(&DepthOfField, &mut DepthOfFieldRuntime)>| {
        for (lens, focused) in &mut lenses {
            focused.focus_distance_m = lens.focus_distance_m;
        }
    };
    let mut scheduler = Scheduler::default();
    scheduler
        .add_with(&RENDER_EXTRACT_WRITE, SystemStage::Extract, focus)
        .named("test.lens");
    scheduler
        .run_stage(SystemStage::Extract, &mut world)
        .unwrap();
    assert_eq!(
        world.expect::<DepthOfFieldRuntime>(camera).focus_distance_m,
        5.0
    );
}

#[test]
fn commands_change_components_at_the_sync_point_with_their_engine_state() {
    let mut world = World::new(1);
    let camera = world.spawn("camera");
    world.insert(camera, Transform::default());
    world.insert(camera, Camera::default());
    let edit = move |commands: Commands<(DepthOfField,)>, lenses: Query<&DepthOfField>| {
        assert!(!lenses.contains(camera));
        commands.insert(
            camera,
            DepthOfField {
                focus_distance_m: 5.0,
                ..DepthOfField::default()
            },
        );
    };
    let mut scheduler = Scheduler::default();
    scheduler.add(SystemStage::Input, edit).named("test.lens");
    scheduler.run_stage(SystemStage::Input, &mut world).unwrap();
    assert_eq!(world.expect::<DepthOfField>(camera).focus_distance_m, 5.0);
    assert!(world.has::<DepthOfFieldRuntime>(camera));
    world.commands().remove::<DepthOfField, _>(camera);
    world.apply_commands();
    assert!(!world.has::<DepthOfField>(camera) && !world.has::<DepthOfFieldRuntime>(camera));

    let commands = world.commands();
    commands.insert(camera, DepthOfField::default());
    commands.remove::<DepthOfField, _>(camera);
    commands.remove::<Camera, _>(camera);
    world.apply_commands();
    assert!(!world.has::<Camera>(camera));
}

#[test]
fn commands_keep_the_order_of_each_entity() {
    let mut world = World::new(1);
    let [first, second] = ["first", "second"].map(|name| world.spawn(name));
    let commands = world.commands();
    commands.insert(second, Projection::default());
    commands.insert(first, Transform::at(1.0, 0.0, 0.0));
    commands.insert(second, Camera::default());
    commands.remove::<Transform, _>(first);
    commands.insert(second, Transform::default());
    commands.insert(first, Transform::at(2.0, 0.0, 0.0));
    world.apply_commands();
    assert!(world.has::<Projection>(second));
    assert_eq!(world.expect::<Transform>(first).position.x, 2.0);
}

#[test]
fn commands_do_not_reach_the_next_owner_of_a_slot() {
    let mut world = World::new(1);
    let gone = world.spawn("gone");
    world.commands().insert(gone, Transform::default());
    world.despawn(gone);
    let live = world.spawn("live");
    assert!(live.index == gone.index && live.generation != gone.generation);
    world.commands().insert(live, Transform::at(3.0, 0.0, 0.0));
    world.apply_commands();
    assert_eq!(world.expect::<Transform>(live).position.x, 3.0);
}

#[test]
fn commands_that_break_a_rule_change_nothing_and_are_reported() {
    let mut world = World::new(1);
    let [lonely, valid] = ["lonely", "valid"].map(|name| world.spawn(name));
    world.commands().insert(lonely, Transform::default());
    world.commands().insert(valid, Transform::default());
    world.commands().insert(lonely, DepthOfField::default());
    let ((), lines) = capture(|| world.apply_commands());
    assert!(world.has::<Transform>(valid));
    assert!(!world.has::<DepthOfField>(lonely) && !world.has::<Transform>(lonely));
    assert_eq!(lines.len(), 1);
    assert!(lines[0].1.contains("DepthOfField needs Camera"));
}

#[test]
#[should_panic(expected = "Transform is added to an entity that is not alive")]
fn a_component_is_not_added_to_an_entity_that_is_gone() {
    let mut world = World::new(1);
    let gone = world.spawn("gone");
    world.despawn(gone);
    world.insert(gone, Transform::default());
}

mod engine_side {
    use super::*;
    #[derive(Clone, Debug, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct NameClash {}
    #[derive(Clone, Debug, Reflect, Resource)]
    #[resource(tuning = "name_clash")]
    pub struct ClashParams {}
    #[derive(Clone, Debug, Reflect)]
    pub struct ClashRequest {}
    impl Request for ClashRequest {}
}
mod game_side {
    use super::*;
    #[derive(Clone, Debug, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct NameClash {}
    #[derive(Clone, Debug, Reflect, Resource)]
    #[resource(tuning = "name_clash")]
    pub struct ClashParams {}
    #[derive(Clone, Debug, Reflect)]
    pub struct ClashRequest {}
    impl Request for ClashRequest {}
}

#[test]
#[should_panic(expected = "game resource name 'NameClash' ")]
fn two_game_resources_of_one_name_are_refused() {
    let mut world = World::new(1);
    world.register_game_resource::<engine_side::NameClash>();
    world.register_game_resource::<game_side::NameClash>();
}
#[test]
#[should_panic(expected = "tuning name 'name_clash' ")]
fn two_tunings_of_one_name_are_refused() {
    let mut world = World::new(1);
    world.register_tuning::<engine_side::ClashParams>(TuningOwner::Engine);
    world.register_tuning::<game_side::ClashParams>(TuningOwner::Game);
}
#[test]
#[should_panic(expected = "request or message name 'ClashRequest' ")]
fn two_requests_of_one_name_are_refused() {
    let mut world = World::new(1);
    world.register_request::<engine_side::ClashRequest>();
    world.register_request::<game_side::ClashRequest>();
}

#[derive(Clone, Debug, Reflect, Component)]
struct CountProbe {
    amount: i32,
}

#[test]
fn the_work_of_a_query_follows_the_smallest_pool() {
    let mut world = World::new(1);
    for index in 0..1000 {
        let entity = world.spawn("");
        world.insert(
            entity,
            Transform {
                position: WorldPosition::new(f64::from(index), 0.0, 0.0),
                ..Default::default()
            },
        );
        if index % 100 == 0 {
            world.insert(entity, CountProbe { amount: index });
        }
    }
    let before = world.visited_entity_count();
    let found = world.query::<(&Transform, &CountProbe)>().iter().count();
    assert_eq!((found, world.visited_entity_count() - before), (10, 10));
    let probe = world.spawn("probe");
    patch(&mut world, probe, r#"{"Transform": {}}"#).unwrap();
    assert!(world.entity_to_json(probe, FieldFilter::Saved)["Components"].contains("Transform"));
}

#[test]
fn a_component_and_a_resource_of_one_name_are_two_things() {
    /// What the player carries
    #[derive(Clone, Debug, Reflect, Component)]
    struct Bag {
        count: u32,
    }
    mod shown {
        use plana_world::Resource;

        #[derive(Clone, Debug, Default, Resource)]
        pub struct Bag {
            pub count: u32,
        }
    }
    fn show_bag(bags: Query<&Bag>, mut shown: ResMut<shown::Bag>) {
        shown.count = bags.iter().map(|bag| bag.count).sum();
    }
    fn fill_bag(mut bags: Query<&mut Bag>) {
        bags.iter_mut().for_each(|bag| bag.count += 1);
    }
    let mut world = World::new(1);
    world.register::<Bag>();
    world.set_resource(shown::Bag::default());
    let bag = world.spawn("bag");
    world.insert(bag, Bag { count: 1 });
    let mut scheduler = Scheduler::default();
    scheduler.add(SystemStage::Gameplay, show_bag);
    scheduler.add(SystemStage::Gameplay, fill_bag);
    scheduler
        .run_stage(SystemStage::Gameplay, &mut world)
        .unwrap();
    assert_eq!(world.resource::<shown::Bag>().unwrap().count, 2);
    let written = scheduler.written_components(SystemStage::Gameplay);
    assert_eq!(written.into_iter().collect::<Vec<_>>(), ["Bag"]);
}

#[test]
fn a_query_lends_the_values_of_all_entities_at_once() {
    let mut world = World::new(1);
    let entities = ["a", "b", "c"].map(|name| world.spawn(name));
    // Not in the order of the entities, and only some of them have both.
    for (index, speed_mps) in [(2, 3.0), (0, 1.0), (1, 2.0)] {
        world.insert(entities[index], Mover { speed_mps });
    }
    world.insert(entities[1], RigidBody::default());

    let mut query = world.split::<Query<(&mut Mover, Option<&mut RigidBody>)>>();
    let mut lent: Vec<_> = query.iter_mut().collect();
    for (mover, body) in &mut lent {
        mover.speed_mps *= 10.0;
        if let Some(body) = body {
            body.mass_kg = mover.speed_mps;
        }
    }
    let read: Vec<_> = lent.iter().map(|(mover, _)| mover.speed_mps).collect();
    assert_eq!(read, [10.0, 20.0, 30.0]);
    let (mover, body) = query.get_mut(entities[1]).unwrap();
    mover.speed_mps += body.unwrap().mass_kg;
    let shared: Vec<_> = query.iter().zip(&query).collect();
    assert_eq!(shared[1].0.0.speed_mps, 40.0);
    assert_eq!(shared[1].1.1.unwrap().mass_kg, 20.0);
    assert!(query.get(entities[2]).unwrap().1.is_none());
}

#[derive(Clone, Component, Debug, Default, Reflect)]
struct Forgotten {
    amount: i32,
}

#[test]
fn a_component_that_nobody_registered_is_reported_with_its_system() {
    let mut world = World::new(1);
    let mut scheduler = Scheduler::default();
    let count = |forgotten: Query<&Forgotten>| {
        let _ = forgotten.into_iter().map(|one| one.amount).sum::<i32>();
    };
    scheduler
        .add(SystemStage::Gameplay, count)
        .named("test.count");
    let failure = scheduler.check_components(&world).unwrap_err();
    assert!(failure.message.contains("test.count") && failure.message.contains("Forgotten"));
    world.register::<Forgotten>();
    scheduler.check_components(&world).unwrap();
}
