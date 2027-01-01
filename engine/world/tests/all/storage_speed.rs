//! How long the storage of the components takes with many entities, to hold a new one against the one before:
//!
//! ```text
//! cargo test --workspace --test all storage_speed -- --ignored --nocapture
//! ```
//!
//! The numbers count only against those of the other storage on the same machine with nothing else running, so none are
//! written down and no test fails by them. Run each a few times: what differs less than two runs of one is noise.
//!
//! What may not grow with the world is counted instead: the entities that a query visits in `system_params`, and what a
//! point to rewind to copies in `engine/runtime/tests/work_counts`.

use std::hint::black_box;
use std::time::{Duration, Instant};

use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With, Without};
use plana_world::world::World;
use plana_world::{Component, Reflect};

const ROUNDS: usize = 9;

#[derive(Clone, Debug, Reflect, Component)]
struct Speed {
    x_mps: f32,
    y_mps: f32,
}
#[derive(Clone, Debug, Reflect, Component)]
struct Health {
    points: f32,
}
/// One of a hundred has it
#[derive(Clone, Debug, Reflect, Component)]
struct Burning {
    seconds_left: f32,
}

fn fill(count: usize) -> (World, Vec<EntityId>) {
    let mut world = World::new(1);
    let mut entities = Vec::with_capacity(count);
    for index in 0..count {
        let entity = world.spawn("");
        world.insert(entity, Transform::at(index as f64, 0.0, 0.0));
        let speed = Speed {
            x_mps: 1.0,
            y_mps: 0.5,
        };
        world.insert(entity, speed);
        world.insert(entity, Health { points: 100.0 });
        if index % 100 == 0 {
            world.insert(entity, Burning { seconds_left: 3.0 });
        }
        entities.push(entity);
    }
    (world, entities)
}

/// The shortest of several rounds, as whatever else the machine does only adds to it. `prepare` is not timed.
fn time<T, R>(mut prepare: impl FnMut() -> T, mut work: impl FnMut(&mut T) -> R) -> Duration {
    let rounds = (0..ROUNDS).map(|_| {
        let mut input = prepare();
        let start = Instant::now();
        let result = black_box(work(&mut input));
        let taken = start.elapsed();
        drop(result);
        taken
    });
    rounds.min().expect("some rounds")
}

fn time_again(mut work: impl FnMut()) -> Duration {
    time(|| (), |()| work())
}

type Rows = Vec<(&'static str, Duration)>;

fn measure_queries(world: &mut World, scattered: &[EntityId]) -> Rows {
    let read = time_again(|| {
        let query = world.query::<(&Speed, &Health)>();
        let products = query.iter().map(|(speed, it)| speed.x_mps * it.points);
        black_box(products.sum::<f32>());
    });
    let write = time_again(|| {
        for (health, speed) in &mut world.split::<Query<(&mut Health, &Speed)>>() {
            health.points += speed.y_mps;
        }
    });
    let transform = time_again(|| {
        for mut place in &mut world.split::<Query<&mut Transform>>() {
            place.edit(|place| place.position.x += 0.01);
        }
    });
    let find_few = time_again(|| {
        let query = world.query_filtered::<&Health, With<Burning>>();
        black_box(query.iter().map(|health| health.points).sum::<f32>());
    });
    let leave_out_few = time_again(|| {
        let query = world.query_filtered::<&Health, Without<Burning>>();
        black_box(query.iter().map(|health| health.points).sum::<f32>());
    });
    let by_id = time_again(|| {
        let query = world.query::<&Health>();
        let found = scattered.iter().filter_map(|&entity| query.get(entity));
        black_box(found.map(|health| health.points).sum::<f32>());
    });
    vec![
        ("read 2 components", read),
        ("write 1, read 1", write),
        ("move each Transform", transform),
        ("find the 1 in 100", find_few),
        ("leave out the 1 in 100", leave_out_few),
        ("get each by its id", by_id),
    ]
}

fn measure_changes(world: &mut World, scattered: &[EntityId]) -> Rows {
    let count = scattered.len();
    let spawn = time(|| (), |()| fill(count));
    let rest = scattered.iter().filter(|it| it.index % 100 != 0);
    let add_and_remove = time_again(|| {
        for &entity in rest.clone() {
            world.insert(entity, Burning { seconds_left: 1.0 });
        }
        for &entity in rest.clone() {
            world.remove::<Burning>(entity);
        }
    });
    let filled = || fill(count).0;
    let despawn = time(filled, |world| {
        for &entity in scattered {
            world.despawn(entity);
        }
    });
    vec![
        ("spawn with 3 components", spawn),
        ("add and remove a component", add_and_remove),
        ("despawn all", despawn),
    ]
}

fn measure_rewinds(world: &mut World, scattered: &[EntityId]) -> Rows {
    let count = scattered.len();
    let filled = || fill(count).0;
    let first = time(filled, |world| world.capture_snapshot().unwrap());
    // A play keeps the one before, and the next shares with it what stayed the same.
    let mut last = world.capture_snapshot().unwrap();
    let mut next_point = |changed: &[EntityId]| {
        let rounds = (0..ROUNDS).map(|_| {
            for &entity in changed {
                world.get_mut::<Health>(entity).unwrap().points += 1.0;
            }
            let start = Instant::now();
            let point = world.capture_snapshot().unwrap();
            let taken = start.elapsed();
            last = point;
            taken
        });
        rounds.min().expect("some rounds")
    };
    let one_changed = next_point(&scattered[..1]);
    let few_changed = next_point(&scattered[..count / 100]);
    let back = time_again(|| world.restore_snapshot(&last).unwrap());
    vec![
        ("first rewind point", first),
        ("next one, 1 changed", one_changed),
        ("next one, 1 in 100 changed", few_changed),
        ("go back", back),
    ]
}

fn measure(count: usize) -> Rows {
    let (mut world, entities) = fill(count);
    // Each step leaps over several blocks.
    let places = (0..count).map(|place| place * 7919 % count);
    let scattered: Vec<_> = places.map(|place| entities[place]).collect();
    [measure_queries, measure_changes, measure_rewinds]
        .into_iter()
        .flat_map(|measure| measure(&mut world, &scattered))
        .collect()
}

#[test]
#[ignore = "only prints times, for a comparison by hand"]
fn of_many_entities() {
    const COUNTS: [usize; 2] = [10_000, 100_000];
    let [few, many] = COUNTS.map(measure);
    let [few_count, many_count] = COUNTS;
    println!("{:28} {few_count:>9} ms {many_count:>9} ms", "entities");
    for ((name, few), (_, many)) in few.iter().zip(&many) {
        let [few, many] = [few, many].map(|time| time.as_secs_f64() * 1000.0);
        println!("{name:28} {few:>12.3} {many:>12.3}");
    }
}
