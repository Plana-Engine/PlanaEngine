//! The same steps as in `cpp/speed.cpp`, with the Rust engine: the best time of each step in ms.

use std::hint::black_box;
use std::time::Instant;

use plana_world::components::{ChildOf, GlobalTransform, Tag, Transform};
use plana_world::query::With;
use plana_world::world::World;

const COUNT: usize = 100_000;
const ROUNDS: usize = 7;

#[derive(Default)]
struct Steps(Vec<(&'static str, f64)>);

impl Steps {
    fn measure<T>(&mut self, name: &'static str, run: impl FnOnce() -> T) -> T {
        let start = Instant::now();
        let result = run();
        let ms = start.elapsed().as_secs_f64() * 1000.0;
        match self.0.iter_mut().find(|(known, _)| *known == name) {
            Some((_, best)) => *best = best.min(ms),
            None => self.0.push((name, ms)),
        }
        result
    }
}

fn main() {
    let mut steps = Steps::default();
    let mut sum = 0.0;
    for _ in 0..ROUNDS {
        let mut world = World::new(1);
        let entities = steps.measure("spawn", || {
            (0..COUNT)
                .map(|index| {
                    let entity = world.spawn("object");
                    world.insert(entity, Transform::at((index % 316) as f64, 0.0, 1.0));
                    entity
                })
                .collect::<Vec<_>>()
        });
        for (index, &entity) in entities.iter().enumerate() {
            if index % 100 == 0 {
                world.insert(entity, Tag::default());
            }
            if index % 10 != 0 {
                let parent = world.entities().make_ref(entities[index - index % 10]);
                world.insert(
                    entity,
                    ChildOf {
                        parent: Some(parent),
                    },
                );
            }
        }
        steps.measure("first sync", || world.sync_transforms());
        sum += steps.measure("read all", || {
            let locals = world.query::<&Transform>();
            locals.iter().map(|local| local.position.x).sum::<f64>()
        });
        sum += steps.measure("read two of all", || {
            let both = world.query::<(&Transform, &GlobalTransform)>();
            both.iter()
                .map(|(local, global)| local.position.x + global.position.x)
                .sum::<f64>()
        });
        sum += steps.measure("read few of all", || {
            let tagged = world.query_filtered::<&Transform, With<Tag>>();
            tagged.iter().map(|local| local.position.x).sum::<f64>()
        });
        sum += steps.measure("get by entity", || {
            entities
                .iter()
                .map(|&entity| world.expect::<Transform>(entity).position.x)
                .sum::<f64>()
        });
        steps.measure("sync, nothing moved", || world.sync_transforms());
        steps.measure("move all", || {
            for &entity in &entities {
                if let Some(mut local) = world.get_mut::<Transform>(entity) {
                    local.edit(|local| local.position.y += 0.01);
                }
            }
        });
        steps.measure("sync, all moved", || world.sync_transforms());
        let saved = steps
            .measure("capture", || world.capture_snapshot())
            .expect("a plain world is captured");
        steps
            .measure("restore", || world.restore_snapshot(&saved))
            .expect("the same world takes it back");
        steps.measure("despawn 100", || {
            for &entity in entities.iter().step_by(10).take(100) {
                world.despawn(entity);
            }
        });
        steps.measure("clear", || world.clear());
    }
    for (name, ms) in &steps.0 {
        println!("{name}\t{ms:.3}");
    }
    black_box(sum);
}
