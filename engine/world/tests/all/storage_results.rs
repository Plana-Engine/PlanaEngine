//! What a play comes to does not depend on how the world keeps its components: a world that goes back and forth in time,
//! or puts entities away, shows after each step the same as one that only plays on.
//!
//! These tests stay as they are while the storage is written anew. They take nothing from `plana_world::pool` and
//! `plana_world::changes`, and expect no recorded values: a storage that hands the entities out in another order after a
//! rewind gives other sums, UUIDs and files here. `queries` says which order that is, and `storage_speed` how long it
//! takes.

use std::fmt::Write as _;

use plana_core::random::RandomStream;
use plana_core::reflect::FieldFilter;
use plana_world::components::{ChildOf, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With, Without};
use plana_world::scene::{load_scene, scene_to_json};
use plana_world::world::params::{ResMut, Sender};
use plana_world::world::{Entities, Request, Snapshot, World};
use plana_world::{Component, Reflect, Resource, SystemParam};

const STEPS: usize = 120;
/// More than one block of 64, so that the entities of a step lie far from each other.
const FIRST_ENTITIES: usize = 300;

/// Nearly everyone has it
#[derive(Clone, Debug, Reflect, Component)]
struct Health {
    #[field(default = 100.0)]
    points: f32,
}
/// Comes and goes
#[derive(Clone, Debug, Reflect, Component)]
struct Poison {
    strength: f32,
    ticks_left: u32,
}
/// A few have it, and it holds memory of its own
#[derive(Clone, Debug, Reflect, Component)]
struct Diary {
    lines: Vec<String>,
    about: Option<EntityRef>,
}
/// Has no fields
#[derive(Clone, Debug, Reflect, Component)]
struct Asleep {}

#[derive(Clone, Debug, Reflect)]
struct WakeRequest {
    who: EntityRef,
}
impl Request for WakeRequest {}

/// Each sum comes out otherwise when the same numbers are added in another order
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Tally {
    health: f32,
    harm: f32,
    woken: u32,
}

fn new_world() -> World {
    let mut world = World::new(7);
    world.register::<Health>();
    world.register::<Poison>();
    world.register::<Diary>();
    world.register::<Asleep>();
    world.register_request::<WakeRequest>();
    world.register_game_resource::<Tally>();
    world
}

#[derive(SystemParam)]
struct Poisoning<'w> {
    victims: Query<'w, (EntityId, &'static mut Health, &'static mut Poison)>,
    tally: ResMut<'w, Tally>,
}
#[derive(SystemParam)]
struct Sleeping<'w> {
    entities: &'w Entities,
    sleepers: Query<'w, (EntityId, Option<&'static Health>), (With<Asleep>, Without<Poison>)>,
    tally: ResMut<'w, Tally>,
    wake: Sender<'w, WakeRequest>,
}

/// What systems do: they go through the entities and add up as they go.
fn run_poison(world: &mut World) {
    let Poisoning {
        mut victims,
        mut tally,
    } = world.split::<Poisoning>();
    let mut cured = Vec::new();
    for (entity, health, poison) in &mut victims {
        health.points -= poison.strength;
        tally.harm = tally.harm * 0.9 + poison.strength;
        poison.ticks_left -= 1;
        if poison.ticks_left == 0 {
            cured.push(entity);
        }
    }
    for entity in cured {
        world.remove::<Poison>(entity);
    }
}
fn watch_sleepers(world: &mut World) {
    let Sleeping {
        entities,
        sleepers,
        mut tally,
        mut wake,
    } = world.split::<Sleeping>();
    for (place, (entity, health)) in sleepers.iter().enumerate() {
        tally.health = tally.health * 0.9 + health.map_or(0.0, |health| health.points);
        if place % 7 == 0 {
            let who = entities.make_ref(entity);
            wake.send(WakeRequest { who });
        }
    }
}

fn pick(random: &mut RandomStream, entities: &[EntityId]) -> Option<EntityId> {
    let place = random.next_u64() as usize % entities.len().max(1);
    entities.get(place).copied()
}

fn spawn_one(world: &mut World, random: &mut RandomStream) {
    let alive = world.entities().all();
    let parent = pick(random, &alive).filter(|_| random.next_u64().is_multiple_of(3));
    let entity = world.spawn(["Rat", "Cat", ""][random.next_u64() as usize % 3]);
    let [x, y, z] = [(); 3].map(|()| f64::from(random.next_f32_in(-50.0, 50.0)));
    world.insert(entity, Transform::at(x, y, z));
    let points = random.next_f32_in(1.0, 100.0);
    world.insert(entity, Health { points });
    if let Some(parent) = parent {
        let parent = Some(world.entities().make_ref(parent));
        world.insert(entity, ChildOf { parent });
    }
}

/// The same in every world that is at this step: its random numbers come from the step alone.
fn play(world: &mut World, step: usize) {
    let mut random = RandomStream::from_keys(&[11, step as u64]);
    let spawn_count = if step == 0 { FIRST_ENTITIES } else { 4 };
    for _ in 0..spawn_count {
        spawn_one(world, &mut random);
    }
    for _ in 0..40 {
        let alive = world.entities().all();
        let Some(entity) = pick(&mut random, &alive) else {
            return;
        };
        match random.next_u64() % 10 {
            0..=2 => {
                let poison = Poison {
                    strength: random.next_f32_in(0.1, 3.0),
                    ticks_left: random.next_i32_in(1, 9) as u32,
                };
                world.insert(entity, poison);
            }
            3 => world.insert(entity, Asleep {}),
            4 => world.remove::<Asleep>(entity),
            5 => world.remove::<Health>(entity),
            6 | 7 => {
                if let Some(mut place) = world.get_mut::<Transform>(entity) {
                    place.edit(|place| place.position.x += 0.1);
                }
            }
            8 => {
                let mut diary = world.get::<Diary>(entity).cloned().unwrap_or_default();
                diary.lines.push(format!("step {step}"));
                let about = pick(&mut random, &alive);
                diary.about = about.and_then(|about| world.entities().find_ref(about));
                world.insert(entity, diary);
            }
            // With all that hangs under it.
            _ => world.despawn(entity),
        }
    }
    run_poison(world);
    watch_sleepers(world);
    // The requests of some steps wait for the next one.
    if step % 3 == 0 {
        for request in world.take_requests::<WakeRequest>() {
            if let Some(sleeper) = world.entities().resolve(&request.who) {
                world.remove::<Asleep>(sleeper);
                world.resource_mut::<Tally>().unwrap().woken += 1;
            }
        }
    }
    world.sync_transforms();
}

/// All that a game, a file or another machine could see of it.
fn describe(world: &World) -> String {
    let mut text = String::new();
    for entity in world.entities().all() {
        let values = world.entity_to_json(entity, FieldFilter::Exact);
        writeln!(text, "{entity:?} {}", values.to_compact_text()).unwrap();
    }
    let poisoned = world.query::<(EntityId, &Poison, Option<&Health>)>();
    let poisoned: Vec<_> = poisoned.iter().map(|(entity, ..)| entity).collect();
    let resources = world.game_resources_to_json(FieldFilter::Exact);
    let requests = world.waiting_requests_to_json();
    writeln!(
        text,
        "{poisoned:?}\n{}\n{}\n{}",
        resources.to_compact_text(),
        requests.to_compact_text(),
        world.uuid_counter()
    )
    .unwrap();
    text
}

/// What a world that only plays on shows after each step.
fn play_on() -> Vec<String> {
    let mut world = new_world();
    let steps = (0..STEPS).map(|step| {
        play(&mut world, step);
        describe(&world)
    });
    steps.collect()
}

#[track_caller]
fn assert_same(world: &World, shown: &[String], step: usize, what: &str) {
    let now = describe(world);
    if now != shown[step] {
        let lines = now.lines().zip(shown[step].lines());
        let (now, expected) = lines
            .into_iter()
            .find(|(now, expected)| now != expected)
            .unwrap_or(("fewer or more lines", ""));
        panic!("step {step}, {what}:\n{now}\ninstead of\n{expected}");
    }
}

#[test]
fn the_steps_reach_everything_that_they_are_to_compare() {
    let mut world = new_world();
    for step in 0..STEPS {
        play(&mut world, step);
    }
    assert!(world.entities().count() > FIRST_ENTITIES / 2);
    assert!(
        world
            .entities()
            .all()
            .iter()
            .any(|it| it.generation.get() > 2)
    );
    assert!(world.query::<&Poison>().iter().count() > 10);
    assert!(world.query::<&Asleep>().iter().count() > 10);
    assert!(world.query::<&Diary>().iter().count() > 10);
    assert!(world.query::<&ChildOf>().iter().count() > 10);
    let tally = world.resource::<Tally>().unwrap();
    assert!(tally.health > 0.0 && tally.harm > 0.0 && tally.woken > 10);
}

#[test]
fn a_world_that_goes_back_and_forth_shows_what_one_that_plays_on_shows() {
    let shown = play_on();
    let mut random = RandomStream::from_keys(&[3]);
    let mut world = new_world();
    let mut kept: Vec<(usize, Snapshot)> = Vec::new();
    let mut jumps = 0;
    let mut step = 0;
    while step < STEPS {
        // Like the runtime, which copies parts ahead of the tick that it can go back to.
        let copies = step % 2 == 0;
        let ahead = copies.then(|| [0, 1].map(|part| world.copy_ahead(part, 2)));
        play(&mut world, step);
        assert_same(&world, &shown, step, "after playing it");
        if random.next_u64().is_multiple_of(5) {
            kept.push((step, world.capture_snapshot().unwrap()));
        }
        drop(ahead);
        if jumps < 40 && !kept.is_empty() && random.next_u64().is_multiple_of(4) {
            jumps += 1;
            let place = random.next_u64() as usize % kept.len();
            let (then, snapshot) = &kept[place];
            world.restore_snapshot(snapshot).unwrap();
            assert_same(&world, &shown, *then, "after going back or forth to it");
            step = *then;
            // What is kept now must be of this time too, not a copy of the time that was left.
            kept[place].1 = world.capture_snapshot().unwrap();
        }
        step += 1;
    }
    assert_eq!(jumps, 40);
}

#[test]
fn entities_that_were_put_away_come_back_as_if_they_had_stayed() {
    let shown = play_on();
    let mut random = RandomStream::from_keys(&[5]);
    let mut world = new_world();
    for step in 0..STEPS {
        play(&mut world, step);
        let alive = world.entities().all();
        let roots = [(); 6].map(|()| pick(&mut random, &alive).unwrap());
        let mut away = world.with_descendants(&roots);
        away.sort_unstable();
        away.dedup();
        let parked = world.park(&away);
        assert_eq!(world.entities().count(), alive.len() - away.len());
        assert!(away.iter().all(|&entity| !world.has::<Transform>(entity)));
        if step % 2 == 0 {
            world.unpark(&parked);
        } else {
            let files = world.parked_files();
            let text = files.write(&parked);
            let entities = parked.with_uuids().to_vec();
            world.unpark(&files.read(text.as_bytes(), entities).unwrap());
        }
        world.sync_transforms();
        assert_same(&world, &shown, step, "after entities were away");
    }
}

#[test]
fn a_scene_that_was_saved_is_saved_the_same_again() {
    let mut world = new_world();
    for step in 0..STEPS {
        play(&mut world, step);
        if step % 20 == 0 {
            let saved = scene_to_json(&world);
            assert!(saved["entities"].elements().len() > 100);
            let mut loaded = new_world();
            load_scene(&mut loaded, &saved).unwrap();
            let again = scene_to_json(&loaded);
            assert_eq!(again.to_compact_text(), saved.to_compact_text());
        }
    }
}
