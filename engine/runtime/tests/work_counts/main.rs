//! Counts the engine's work on a crowd of enemies instead of timing it, because counts are the same on every machine.
//! The limits are rules, not recorded values: normal new features do not reach them.
//!
//! A program of its own: allocations are counted for the whole process.
#![cfg(target_os = "linux")]

mod allocation_count;

use std::sync::{Mutex, MutexGuard, PoisonError};

use plana_core::asset_path::PrefabPath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_playtest::game_config;
use plana_render::scene::RenderScene;
use plana_render_extract::{FrameRequest, HistoryUse, RenderExtractor};
use plana_runtime::runtime::Runtime;
use plana_world::entity::EntityRef;
use plana_world::prefab::SpawnOptions;

use allocation_count::allocation_count;

const ENEMY: &str = "game://prefabs/enemy.prefab.json";
/// The enemy and its weapon.
const ENTITIES_PER_ENEMY: usize = 2;

fn capsule() -> Json {
    json_object! {
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/capsule" },
    }
}
fn walking_mannequin() -> Json {
    let mut body = mannequin();
    let clip = "engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFast";
    body.set(
        "AnimationClipPlayer",
        json_object! { "clip_asset_path": clip },
    );
    body
}
fn mannequin_with_graph() -> Json {
    let mut body = mannequin();
    let graph = "engine://animation_graphs/humanoid_blend_space.animgraph.json";
    body.set("AnimationGraphPlayer", json_object! { "graph": graph });
    body
}
fn mannequin() -> Json {
    let part = |name: &str| format!("engine://models/ual_mannequin/ual_mannequin.glb/{name}");
    json_object! {
        "Mesh": json_object! { "mesh_asset_path": part("mesh_Mannequin") },
        "SkinnedMesh": json_object! {
            "avatar_asset_path": part("avatar"), "skeleton_asset_path": part("skeleton"),
        },
        "Animator": Json::object(),
    }
}

/// A drifting physics body that holds a weapon.
fn enemy_prefab(body: &Json) -> Json {
    let mut enemy = json_object! {
        "Transform": Json::object(),
        "Collider": json_object! { "shape": "Capsule" },
        "RigidBody": json_object! {
            "gravity_scale": 0.0, "initial_linear_velocity_mps": vec![1.0, 0.0, 0.0],
        },
    };
    for (name, component) in body.members() {
        enemy.set(name, component.clone());
    }
    let weapon = json_object! {
        "Transform": Json::object(),
        "ChildOf": json_object! { "parent": "Enemy" },
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
    };
    json_object! {
        "schema_version": 5,
        "scene_name": "enemy",
        "entities": vec![
            json_object! { "name": "Enemy", "components": enemy },
            json_object! { "name": "Weapon", "components": weapon },
        ],
    }
}

#[derive(Clone, Copy, Debug)]
struct WorkCount {
    visited_entities: u64,
    allocations: u64,
}

#[derive(Debug)]
struct CrowdWork {
    spawn_tick: WorkCount,
    tick: WorkCount,
    drawn_tick: WorkCount,
    despawn_tick: WorkCount,
}

fn count_work(runtime: &mut Runtime, work: impl FnOnce(&mut Runtime)) -> WorkCount {
    let visited = runtime.world.visited_entity_count();
    let allocations = allocation_count();
    work(runtime);
    WorkCount {
        allocations: allocation_count() - allocations,
        visited_entities: runtime.world.visited_entity_count() - visited,
    }
}

/// The smallest of several rounds: loading threads may still allocate during one of them.
fn count_repeated_work(runtime: &mut Runtime, work: impl Fn(&mut Runtime)) -> WorkCount {
    let rounds = [(); 5].map(|()| count_work(runtime, &work));
    WorkCount {
        visited_entities: rounds
            .iter()
            .map(|round| round.visited_entities)
            .min()
            .unwrap(),
        allocations: rounds.iter().map(|round| round.allocations).min().unwrap(),
    }
}

fn step(runtime: &mut Runtime) {
    assert_eq!(runtime.step_frames(1).unwrap(), 1);
}

fn draw(runtime: &mut Runtime) -> RenderScene {
    let extractor: &mut RenderExtractor = runtime.world.service_mut().unwrap();
    extractor.request(FrameRequest {
        history: HistoryUse::Record,
        wait_for_assets: true,
        ..FrameRequest::default()
    });
    step(runtime);
    let extractor: &mut RenderExtractor = runtime.world.service_mut().unwrap();
    extractor.take_scene().unwrap()
}

fn spawn_enemies(runtime: &mut Runtime, count: usize) -> Vec<EntityRef> {
    const PER_ROW: usize = 50;
    const SPACING_M: f64 = 3.0;
    let prefab = PrefabPath::from_text(ENEMY);
    let commands = runtime.world.commands();
    (0..count)
        .map(|index| {
            let (row, column) = (index / PER_ROW, index % PER_ROW);
            let [x, z] = [column, row].map(|place| place as f64 * SPACING_M);
            commands.spawn_prefab(&prefab, SpawnOptions::at(WorldPosition::new(x, 0.0, z)))
        })
        .collect()
}

/// One crowd at a time, as allocations are counted for the whole process.
fn wait_for_turn() -> MutexGuard<'static, ()> {
    static TURN: Mutex<()> = Mutex::new(());
    TURN.lock().unwrap_or_else(PoisonError::into_inner)
}

fn count_crowd_work(body: &Json, enemy_count: usize) -> CrowdWork {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("game");
    std::fs::create_dir_all(game.join("prefabs")).unwrap();
    let prefab = enemy_prefab(body).to_compact_text();
    std::fs::write(game.join("prefabs/enemy.prefab.json"), prefab).unwrap();
    let mut config = game_config("template_3d", folder.path());
    config.files.game_content_root = Some(game);
    config.scene = None;
    let mut runtime = Runtime::new(config, None).unwrap();
    step(&mut runtime);

    let mut enemies = Vec::new();
    let spawn_tick = count_work(&mut runtime, |runtime| {
        enemies = spawn_enemies(runtime, enemy_count);
        step(runtime);
    });
    let entity_count = enemy_count * ENTITIES_PER_ENEMY;
    assert!(runtime.world.entities().count() >= entity_count);
    for _ in 0..5 {
        assert_eq!(draw(&mut runtime).objects.len(), entity_count);
    }
    let tick = count_repeated_work(&mut runtime, step);
    let drawn_tick = count_repeated_work(&mut runtime, |runtime| {
        draw(runtime);
    });
    let despawn_tick = count_work(&mut runtime, |runtime| {
        for enemy in &enemies {
            runtime.world.commands().despawn(*enemy);
        }
        step(runtime);
    });
    assert!(runtime.world.entities().count() < enemy_count);
    CrowdWork {
        spawn_tick,
        tick,
        drawn_tick,
        despawn_tick,
    }
}

/// Four times the enemies may cost five times the work: a search through the crowd for each enemy costs up to sixteen.
fn check_work_grows_with_crowd(body: &Json) {
    let _turn = wait_for_turn();
    let small = count_crowd_work(body, 250);
    let large = count_crowd_work(body, 1000);
    for (phase, small, large) in [
        ("spawn tick", small.spawn_tick, large.spawn_tick),
        ("tick", small.tick, large.tick),
        ("drawn tick", small.drawn_tick, large.drawn_tick),
        ("despawn tick", small.despawn_tick, large.despawn_tick),
    ] {
        assert!(
            large.visited_entities <= small.visited_entities * 5
                && large.allocations <= small.allocations * 5,
            "{phase}: something goes through the whole crowd once per enemy: {small:?}, then {large:?}"
        );
    }
}

fn check_enemies_allocate_nothing(body: &Json) {
    const FEW: usize = 1000;
    const MANY: usize = 5000;
    /// A list that grows with the crowd allocates a few times more; what is allocated per enemy goes over this.
    const ALLOWED: u64 = (MANY - FEW) as u64 / 10;
    let _turn = wait_for_turn();
    let few = count_crowd_work(body, FEW);
    let many = count_crowd_work(body, MANY);
    assert!(few.spawn_tick.allocations > FEW as u64);
    for (phase, few, many) in [
        ("tick", few.tick, many.tick),
        ("drawn tick", few.drawn_tick, many.drawn_tick),
    ] {
        assert!(
            many.allocations <= few.allocations + ALLOWED,
            "{phase}: {} allocations with {FEW} enemies, {} with {MANY}",
            few.allocations,
            many.allocations
        );
    }
}

#[test]
fn four_times_the_enemies_cost_about_four_times_the_work() {
    check_work_grows_with_crowd(&capsule());
}

#[test]
fn four_times_the_animated_enemies_cost_about_four_times_the_work() {
    check_work_grows_with_crowd(&walking_mannequin());
}

#[test]
fn enemies_that_are_only_there_allocate_nothing() {
    check_enemies_allocate_nothing(&capsule());
}

#[test]
fn animated_enemies_allocate_nothing() {
    check_enemies_allocate_nothing(&walking_mannequin());
}

#[test]
fn animated_enemies_that_share_a_graph_allocate_nothing() {
    check_enemies_allocate_nothing(&mannequin_with_graph());
}
