use std::time::Instant;
use std::{env, fs};

use rapier_trial::character::Character;
use rapier_trial::cloth;
use rapier_trial::cloth::own::OwnSettings;
use rapier_trial::cloth::quality::ClothFaults;
use rapier_trial::cloth::soft_body::SoftBodySettings;
use rapier_trial::parallel::{map_worlds, on_one_thread, on_threads};
use rapier_trial::quality::{Faults, read_poses};
use rapier_trial::ragdoll::{
    RagdollHooks, RagdollSettings, TwistLimit, WorldSettings, add_ragdoll, add_static_boxes, new_world, simulate_fall,
};
use rapier_trial::rapier::prelude::*;
use rapier_trial::replay::crowd;
use rapier_trial::starts::{Fall, falls, write_falls};
use rapier_trial::terrain::{hills, terrain};
use rapier_trial::water::{Hull, float};

const FALLS: u32 = 96;
const USAGE: &str = "write-falls <path> | ragdoll <poses that the Jolt program wrote> | cloth <recordings..> \
                     | crowd <bodies> <ragdolls> <threads> | small-costs";

fn main() {
    let arguments: Vec<String> = env::args().skip(1).collect();
    let words: Vec<&str> = arguments.iter().map(String::as_str).collect();
    match words[..] {
        ["write-falls", path] => fs::write(path, write_falls(&falls(FALLS))).unwrap(),
        ["ragdoll", jolt_poses] => compare_ragdolls(jolt_poses),
        ["cloth", ..] => words[1..].iter().for_each(|path| compare_cloth(path)),
        ["small-costs"] => time_character_and_buoyancy(),
        ["crowd", bodies, ragdolls, threads] => {
            time_crowd(bodies.parse().unwrap(), ragdolls.parse().unwrap(), threads.parse().unwrap());
        }
        _ => panic!("{USAGE}"),
    }
}

fn compare_ragdolls(jolt_poses: &str) {
    let falls = falls(FALLS);
    println!("{:60} {} | us per ragdoll step", "", Faults::header());
    if let Ok(bytes) = fs::read(jolt_poses) {
        let pairs: Vec<_> = falls.iter().zip(read_poses(&bytes, falls.len())).collect();
        let faults = Faults::all(map_worlds(&pairs, |(fall, poses)| Faults::of(fall, poses)));
        println!("{:60} {}", "Jolt, the engine's settings", faults.row());
    }
    let base = RagdollSettings {
        contacts_ahead_m: 1.0,
        additional_iterations: 4,
        joint_friction: true,
        twist: TwistLimit::AroundHalfwayAxis,
    };
    let world = WorldSettings::default();
    let twice = WorldSettings { internal_iterations: 2, ..world };
    let plain = RagdollSettings {
        contacts_ahead_m: 0.0,
        additional_iterations: 0,
        joint_friction: false,
        twist: TwistLimit::AroundParentAxis,
    };
    let trials = [
        (world, plain),
        (world, RagdollSettings { additional_iterations: 4, ..plain }),
        (twice, RagdollSettings { twist: TwistLimit::AroundParentAxis, ..base }),
        (world, base),
        (twice, base),
        (twice, RagdollSettings { additional_iterations: 8, ..base }),
    ];
    for (world, settings) in trials {
        let faults = Faults::all(map_worlds(&falls, |fall| Faults::of(fall, &simulate_fall(fall, world, settings))));
        let name = format!(
            "ahead {}, {}+{}, inner {}, warm {}, friction {}, {:?}",
            settings.contacts_ahead_m,
            world.iterations,
            settings.additional_iterations,
            world.internal_iterations,
            world.warmstart_joints,
            settings.joint_friction,
            settings.twist
        );
        println!("{name:60} {} | {:6.1}", faults.row(), microseconds_per_ragdoll(&falls, world, settings));
    }
}

/// All falls in one world on one thread, during the first two seconds.
fn microseconds_per_ragdoll(falls: &[Fall], world: WorldSettings, settings: RagdollSettings) -> f64 {
    const TICKS: usize = 120;
    on_one_thread(|| {
        let mut world = new_world(world);
        let mut ragdolls = Vec::new();
        for (id, fall) in falls.iter().enumerate() {
            let offset = Vector::new((id % 10) as Real * 50.0, 0.0, (id / 10) as Real * 50.0);
            add_static_boxes(&mut world, fall, offset);
            ragdolls.push(add_ragdoll(&mut world, id as u32, fall, offset, settings));
        }
        let start = Instant::now();
        for _ in 0..TICKS {
            for ragdoll in &ragdolls {
                ragdoll.follow_swing(&mut world);
            }
            world.step_with_events(&RagdollHooks, &());
        }
        start.elapsed().as_secs_f64() * 1e6 / (TICKS * falls.len()) as f64
    })
}

fn compare_cloth(path: &str) {
    let recording = cloth::recording::read(&fs::read(path).unwrap());
    let row = |name: &str, positions: &[Vec<cloth::Vec3>], us: f64| {
        println!("{name:46} {} | {us:6.0} us", ClothFaults::of(&recording, positions).row());
    };
    println!("\n{path}\n{:46} {}", "", ClothFaults::header());
    let jolt: Vec<_> = recording.ticks.iter().map(|tick| tick.jolt_positions.clone()).collect();
    row("Jolt, the engine's settings", &jolt, 0.0);
    let timed = |simulate: &dyn Fn() -> Vec<Vec<cloth::Vec3>>| {
        let start = Instant::now();
        let positions = simulate();
        (positions, start.elapsed().as_secs_f64() * 1e6 / recording.ticks.len() as f64)
    };
    for (substeps, iterations) in [(1, 6), (4, 1), (8, 1)] {
        let settings = OwnSettings { substeps, iterations, stretch_compliance: 1e-6, bend_compliance: 100.0 };
        let (positions, us) = timed(&|| cloth::own::simulate(&recording, settings));
        row(&format!("own, {substeps} substeps x {iterations}"), &positions, us);
    }
    for (additional_iterations, inner_iterations, edge_hz) in [(0, 3, 30.0), (0, 3, 200.0), (4, 3, 200.0)] {
        let settings = SoftBodySettings { additional_iterations, inner_iterations, edge_hz, bend_hz: 1.0 };
        let (positions, us) = on_one_thread(|| timed(&|| cloth::soft_body::simulate(&recording, settings)));
        row(&format!("soft body 4+{additional_iterations} inner {inner_iterations}, {edge_hz} Hz"), &positions, us);
    }
}

fn time_crowd(bodies: u32, ragdolls: u32, threads: usize) {
    const TICKS: usize = 300;
    let ms = on_threads(threads, || {
        let mut crowd = crowd(bodies, ragdolls, 2);
        let mut ms = Vec::with_capacity(TICKS);
        for _ in 0..TICKS {
            let start = Instant::now();
            crowd.step();
            ms.push(start.elapsed().as_secs_f64() * 1e3);
        }
        ms
    });
    let slowest = ms.iter().copied().fold(0.0, f64::max);
    let mean = ms.iter().sum::<f64>() / TICKS as f64;
    let bits = size_of::<Real>() * 8;
    println!(
        "Rapier f{bits} {bodies:5} bodies {ragdolls:3} ragdolls {threads} threads: {mean:.2} ms a step, slowest {slowest:.2}"
    );
}

fn time_character_and_buoyancy() {
    const RUNS: usize = 6000;
    let us = |start: Instant| start.elapsed().as_secs_f64() * 1e6 / RUNS as f64;
    on_one_thread(|| {
        let mut world = new_world(WorldSettings::default());
        world.insert_collider(terrain(257, 256.0, hills), None);
        let floor = ColliderBuilder::cuboid(40.0, 0.5, 40.0).translation(Vector::Y * 30.0);
        world.insert_collider(floor, None);
        world.step();
        for (ground, height) in [("hills", hills(0.0, 0.0) + 0.05), ("a level floor", 30.5)] {
            for speed in [0.0, 4.0] {
                let mut character = Character::standing_at(Vector::new(0.0, height, 0.0));
                let start = Instant::now();
                for tick in 0..RUNS {
                    let (sin, cos) = (tick as Real * 0.01).sin_cos();
                    character.step(&mut world, Vector::new(sin, 0.0, cos) * speed);
                }
                println!("a character on {ground} at {speed} m/s: {:.1} us a tick", us(start));
            }
        }

        let hull = Hull::new(Cuboid::new(Vector::new(0.5, 0.3, 0.4)).to_trimesh());
        let (body, _) = world.insert(RigidBodyBuilder::dynamic(), ColliderBuilder::cuboid(0.5, 0.3, 0.4));
        let start = Instant::now();
        for _ in 0..RUNS {
            float(&mut world.bodies[body], &hull, 0.1, None, -9.81, 1.0 / 60.0);
        }
        println!("a floating crate: {:.2} us a tick", us(start));
    });
}
