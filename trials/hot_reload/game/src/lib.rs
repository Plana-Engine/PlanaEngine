//! A game that the trial edits while it runs.

mod doors;
mod patrol;
mod more_doors {
    include!(concat!(env!("OUT_DIR"), "/more_doors.rs"));
}

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_world::scheduler::Scheduler;
use plana_world::world::World;
use trial_engine::GameModule;

const ENTITIES: u64 = 300;

struct Game;

impl GameModule for Game {
    fn register(&self, world: &mut World) {
        doors::register_door_components(world);
        more_doors::register(world);
        patrol::register(world);
    }

    fn add_systems(&self, systems: &mut Scheduler) {
        doors::add_door_systems(systems);
        more_doors::add_systems(systems);
        patrol::add_systems(systems);
    }

    fn scene(&self) -> Json {
        let entity = |number: u64| {
            json_object! {
                "Uuid": Uuid { high: 0x1000_0000_0000_4000, low: 0x8000_0000_0000_0000 + number }.to_string(),
                "Name": format!("Guard {number}"),
                "Components": json_object! {
                    "Transform": json_object! {},
                    "Patrol": json_object! { "SpeedMps": 1.0 + number as f64 * 0.01 },
                    "Door": json_object! { "RequiredKey": "red" },
                },
            }
        };
        json_object! {
            "SchemaVersion": plana_world::scene::SCHEMA_VERSION,
            "SceneName": "guards",
            "Entities": Json::Array((1..=ENTITIES).map(entity).collect()),
        }
    }
}

trial_engine::game_module!(Game);
