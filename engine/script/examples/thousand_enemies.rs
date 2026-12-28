//! What a tick of the same rules costs in Rust and in Luau, for 1,000 enemies that go after a player.

use std::path::Path;
use std::time::Instant;

use plana_core::json::Json;
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_script::{EngineTypes, LuauGame};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

const ENEMIES: usize = 1000;
const TICKS: usize = 2000;

#[derive(Clone, Debug, Reflect, Component)]
struct Enemy {
    #[field(default = 3.0)]
    speed_mps: f64,
    unseen_for_sec: f64,
    is_chasing: bool,
}

struct RustGame;
impl Game for RustGame {
    fn name(&self) -> &'static str {
        "bench"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.component::<Enemy>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::Gameplay, chase);
    }
}

fn chase(time: Res<FixedTime>, mut enemies: Query<(&mut Enemy, &mut Transform)>) {
    let step = f64::from(time.delta_sec);
    let player = WorldPosition {
        x: 0.0,
        y: 0.0,
        z: 0.0,
    };
    for (enemy, mut place) in &mut enemies {
        let distance = place.position.distance_to(player);
        if distance < 6.0 {
            enemy.is_chasing = true;
            enemy.unseen_for_sec = 0.0;
        } else {
            enemy.unseen_for_sec += step;
            enemy.is_chasing = enemy.unseen_for_sec < 3.0;
        }
        if enemy.is_chasing && distance > 1.0 {
            let way = player.offset_from(place.position).as_vec3().normalize();
            let moved: Vec3 = way * (enemy.speed_mps * step) as f32;
            place.edit(|place| {
                place.position.x += f64::from(moved.x);
                place.position.y += f64::from(moved.y);
                place.position.z += f64::from(moved.z);
            });
        }
    }
}

const SCRIPT: &str = r#"--!strict
local Enemy = plana.component("Enemy", { SpeedMps = 3, UnseenForSec = 0, IsChasing = false })
local chase = plana.system("chase", "Gameplay")
local time = chase:time()
local enemies = chase:query(plana.write(Enemy), plana.write(plana.Transform))
local player = plana.position(0, 0, 0)
chase:run(function()
	local step = time.DeltaSec
	for _, enemy, place in enemies:each() do
		local at = place.Position
		local distance = at:distance_to(player)
		if distance < 6 then
			enemy.IsChasing = true
			enemy.UnseenForSec = 0
		else
			enemy.UnseenForSec += step
			enemy.IsChasing = enemy.UnseenForSec < 3
		end
		if enemy.IsChasing and distance > 1 then
			place.Position = at + vector.normalize(player - at) * (enemy.SpeedMps * step)
		end
	end
end)
return nil
"#;

fn new_world() -> World {
    let mut world = World::new(1);
    world.register::<Transform>();
    world.set_resource(FixedTime::default());
    world
}

fn measure(name: &str, game: &dyn Game) -> f64 {
    let mut world = new_world();
    game.register_types(&mut GameTypes::new(&mut world));
    let mut systems = Scheduler::default();
    game.add_systems(&mut GameSystems::new(&mut systems, &world, "bench"));
    for index in 0..ENEMIES {
        let entity = world.spawn(&format!("Enemy{index}"));
        let position = WorldPosition {
            x: 5.0 + index as f64,
            y: 0.0,
            z: index as f64,
        };
        world.insert(
            entity,
            Transform {
                position,
                ..Transform::default()
            },
        );
        let entity = world.entities().make_ref(entity);
        let queued = world.queue_component(entity, "Enemy", Json::object());
        queued.expect("registered");
    }
    world.apply_commands();
    systems.build().expect("one system");
    let mut best = f64::MAX;
    for _ in 0..TICKS / 100 {
        let start = Instant::now();
        for _ in 0..100 {
            systems
                .run_stage(SystemStage::Gameplay, &mut world)
                .expect("it runs");
        }
        best = best.min(start.elapsed().as_secs_f64() * 1e6 / 100.0);
    }
    println!(
        "{name}: {best:.1} us per tick, {:.1} ns per enemy",
        best * 1e3 / ENEMIES as f64
    );
    best
}

fn main() {
    plana_core::logging::start();
    let folder = tempfile_folder();
    let engine = EngineTypes::of(&new_world());
    let start = Instant::now();
    let luau = LuauGame::load("bench", &folder, &engine).expect("the script is right");
    println!(
        "reading the script: {:.2} ms",
        start.elapsed().as_secs_f64() * 1e3
    );
    let rust = measure("Rust", &RustGame);
    measure_luau_alone(&luau);
    measure_one_access(&luau);
    let luau = measure("Luau", &luau);
    println!("Luau takes {:.0} times as long", luau / rust);
}

/// The same rules on tables of Luau, without the engine: no way to reach the world can be faster than this.
fn measure_luau_alone(game: &LuauGame) -> f64 {
    let run: mlua::Function = game.lua().load(ALONE).eval().expect("the script is right");
    let mut best = f64::MAX;
    for _ in 0..TICKS / 100 {
        let start = Instant::now();
        for _ in 0..100 {
            run.call::<()>(1.0 / 60.0).expect("it runs");
        }
        best = best.min(start.elapsed().as_secs_f64() * 1e6 / 100.0);
    }
    println!("Luau without the engine: {best:.1} us per tick");
    best
}

/// Reading or writing one number through the binding library, whatever the engine does behind it.
fn measure_one_access(game: &LuauGame) {
    struct Number(f64);
    impl mlua::UserData for Number {
        fn add_methods<M: mlua::UserDataMethods<Self>>(methods: &mut M) {
            methods.add_meta_method("__index", |_, this, _: mlua::LuaString| Ok(this.0));
        }
    }
    let script = "return function(number) local sum = 0 for i = 1, 100000 do sum += number.SpeedMps end return sum end";
    let run: mlua::Function = game.lua().load(script).eval().expect("the script is right");
    let number = game.lua().create_userdata(Number(1.0)).expect("made");
    let mut best = f64::MAX;
    for _ in 0..20 {
        let start = Instant::now();
        run.call::<f64>(&number).expect("it runs");
        best = best.min(start.elapsed().as_secs_f64() * 1e9 / 1e5);
    }
    println!("one access through the library: {best:.0} ns");
}

const ALONE: &str = r#"
local enemies = {}
for index = 1, 1000 do
	enemies[index] = { SpeedMps = 3, UnseenForSec = 0, IsChasing = false, Position = vector.create(4 + index, 0, index - 1) }
end
local player = vector.zero
return function(step)
	for _, enemy in enemies do
		local at = enemy.Position
		local distance = vector.magnitude(at - player)
		if distance < 6 then
			enemy.IsChasing = true
			enemy.UnseenForSec = 0
		else
			enemy.UnseenForSec += step
			enemy.IsChasing = enemy.UnseenForSec < 3
		end
		if enemy.IsChasing and distance > 1 then
			enemy.Position = at + vector.normalize(player - at) * (enemy.SpeedMps * step)
		end
	end
end
"#;

fn tempfile_folder() -> std::path::PathBuf {
    let folder = Path::new("/home/user/bench");
    std::fs::write(folder.join("content/scripts/chase.luau"), SCRIPT).expect("a folder to write");
    folder.to_owned()
}
