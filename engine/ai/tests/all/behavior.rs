use std::sync::Arc;
use std::sync::atomic::{AtomicU32, Ordering};

use log::Level;
use plana_ai::behavior::{
    AiController, Behavior, BehaviorEventRequest, BehaviorRuntime, BehaviorService,
};
use plana_ai::perception::{Perceivable, Perception};
use plana_core::asset_path::BehaviorPath;
use plana_core::files::MemoryFiles;
use plana_core::json::Json;
use plana_core::logging::{capture, listen, start};
use plana_core::string_id::StringId;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::time::{FixedTime, TimePause};

use crate::Scene;

pub const WATCHER: &str = r#"{
    "schema_version": 1,
    "initial_state": "patrol",
    "transitions": [
        {"from": "patrol", "to": "chase", "when": "SeesTarget"},
        {"from": "chase", "to": "patrol", "when": "Event", "event": "calm"},
        {"from": "chase", "to": "search", "when": "NotSeenFor", "after_sec": 0.5},
        {"from": "search", "to": "chase", "when": "SeesTarget"},
        {"from": "search", "to": "patrol", "when": "TimeInState", "after_sec": 1.0}
    ]
}"#;
const PATH: &str = "engine://ai/watcher.behavior.json";
const TICKS_PER_SEC: usize = 60;
const IN_SIGHT_Z: f64 = -5.0;
const OUT_OF_SIGHT_Z: f64 = 20.0;

struct Watch {
    scene: Scene,
    watcher: EntityId,
    controller: EntityId,
    target: EntityId,
}

impl Watch {
    fn new() -> Self {
        let files = MemoryFiles::default();
        files.set(PATH, WATCHER);
        let mut scene = Scene::new(files);
        let watcher = scene.spawn("Watcher", [0.0; 3]);
        scene.world.insert(watcher, Perception::default());
        let controller = scene.world.spawn("WatcherController");
        let behavior = Behavior {
            behavior: Some(BehaviorPath::from_text(PATH)),
        };
        scene.world.insert(controller, behavior);
        let target = scene.spawn("Target", [0.0, 0.0, OUT_OF_SIGHT_Z]);
        scene.world.insert(target, Perceivable::default());
        let mut watch = Self {
            scene,
            watcher,
            controller,
            target,
        };
        let watcher = watch.scene.make_ref(watch.watcher);
        watch.steer(watcher);
        watch
    }

    fn steer(&mut self, controlled: EntityRef) {
        (self.scene.world).insert(
            self.controller,
            AiController {
                controlled: Some(controlled),
            },
        );
    }

    fn move_target(&mut self, z: f64) {
        self.scene.put(self.target, [0.0, 0.0, z]);
    }

    fn set_time(&mut self, delta_sec: f32, pause: TimePause) {
        self.scene.world.set_resource(FixedTime {
            delta_sec,
            pause,
            ..FixedTime::default()
        });
    }

    fn after(&mut self, ticks: usize) -> &str {
        for _ in 0..ticks {
            self.scene.tick();
        }
        let runtime = self.scene.world.expect::<BehaviorRuntime>(self.controller);
        runtime.state.map_or("", StringId::text)
    }

    fn send_event(&mut self, agent: EntityId, event: &str) {
        let request = BehaviorEventRequest {
            agent: self.scene.make_ref(agent),
            event: StringId::new(event),
        };
        self.scene.world.send_request(request);
    }
}

#[test]
fn a_behavior_moves_between_states_on_sight_lost_sight_and_time() {
    let mut watch = Watch::new();
    assert_eq!(watch.after(10), "patrol");
    watch.move_target(IN_SIGHT_Z);
    assert_eq!(watch.after(1), "chase");

    watch.move_target(OUT_OF_SIGHT_Z);
    assert_eq!(watch.after(TICKS_PER_SEC / 2 - 1), "chase");
    assert_eq!(watch.after(1), "search");
    assert_eq!(watch.after(TICKS_PER_SEC - 1), "search");
    assert_eq!(watch.after(1), "patrol");
}

#[test]
fn time_in_a_state_stands_still_in_a_pause_and_runs_slower_in_slow_motion() {
    let mut watch = Watch::new();
    watch.move_target(IN_SIGHT_Z);
    watch.after(1);
    watch.move_target(OUT_OF_SIGHT_Z);
    assert_eq!(watch.after(TICKS_PER_SEC / 2), "search");

    let tick_sec = FixedTime::default().delta_sec;
    watch.set_time(tick_sec, TimePause::ByTools);
    assert_eq!(watch.after(TICKS_PER_SEC), "search");
    watch.set_time(tick_sec * 0.25, TimePause::None);
    assert_eq!(watch.after(TICKS_PER_SEC), "search");
    watch.set_time(tick_sec, TimePause::None);
    assert_eq!(watch.after(TICKS_PER_SEC * 3 / 4), "patrol");
}

#[test]
fn a_behavior_takes_the_events_of_the_game_and_the_first_transition_that_holds() {
    let mut watch = Watch::new();
    watch.move_target(IN_SIGHT_Z);
    assert_eq!(watch.after(2), "chase");
    let controller = watch.controller;
    watch.send_event(controller, "loud");
    assert_eq!(watch.after(1), "chase");
    watch.send_event(controller, "calm");
    assert_eq!(watch.after(1), "patrol");
    assert_eq!(watch.after(1), "chase");

    let watcher = watch.watcher;
    watch.send_event(watcher, "calm");
    let ((), logged) = capture(|| assert_eq!(watch.after(1), "chase"));
    assert!((logged.iter()).any(|(_, text)| text.ends_with("has no Behavior")));
}

#[test]
fn a_behavior_reads_the_senses_of_the_entity_its_controller_steers() {
    let mut watch = Watch::new();
    watch.steer(EntityRef::default());
    watch.move_target(IN_SIGHT_Z);
    assert_eq!(watch.after(2), "patrol");
    let watcher = watch.scene.make_ref(watch.watcher);
    watch.steer(watcher);
    assert_eq!(watch.after(1), "chase");
}

#[test]
fn a_behavior_without_a_file_is_told_of_once() {
    let mut watch = Watch::new();
    let nobody = watch.scene.world.spawn("Nobody");
    watch.scene.world.insert(nobody, AiController::default());
    watch.scene.world.insert(nobody, Behavior::default());
    start();
    let warned = Arc::new(AtomicU32::new(0));
    let count = warned.clone();
    let listening = listen(move |message| {
        if message.text == "Behavior: a component names no file, so it does nothing" {
            count.fetch_add(1, Ordering::Relaxed);
        }
    });
    watch.after(3);
    drop(listening);
    assert_eq!(warned.load(Ordering::Relaxed), 1);
}

#[test]
fn a_behavior_whose_state_got_another_name_starts_again() {
    let mut watch = Watch::new();
    assert_eq!(watch.after(1), "patrol");
    // What the live reload of a changed file does.
    let renamed = Json::parse(WATCHER.replace("patrol", "wander").as_bytes()).unwrap();
    let service = watch.scene.world.service_mut::<BehaviorService>().unwrap();
    service.behaviors.set_json(PATH, &renamed).unwrap();
    let (state, logged) = capture(|| watch.after(2).to_owned());
    assert_eq!(state, "wander");
    assert!(
        matches!(&logged[..], [(Level::Warn, text)] if text.contains("'patrol'")),
        "{logged:?}"
    );
    watch.move_target(IN_SIGHT_Z);
    assert_eq!(watch.after(1), "chase");
}
