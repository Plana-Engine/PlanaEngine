use std::cell::{Cell, RefCell};
use std::rc::Rc;

use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_world::components::{Camera, Transform};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{
    Access, Accessed, ScopeOrder, Stage, StageRules, System, SystemStage, WhilePaused,
};
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::params::{MessageWriter, Messages, Res, ResMut, Sender, Taker};
use plana_world::world::{Message, Request, World};
use plana_world::{NamedEnum, Reflect, Resource, SystemParam, ViewModel};

use crate::{fails, message};

#[derive(Clone, Debug, Reflect)]
struct BumpMessage {
    strength: i32,
}
impl Message for BumpMessage {}

#[derive(Clone, Debug, Reflect)]
struct PlayOnceRequest {
    /// Payload
    value: i32,
}
impl Request for PlayOnceRequest {}

#[derive(Clone, Default, Resource)]
struct StepClock {
    ticks: u64,
    elapsed_sec: f64,
}

type Log = Rc<RefCell<Vec<String>>>;

fn logging<'s>(
    systems: &'s mut Scheduler,
    log: &Log,
    name: &str,
    stage: SystemStage,
) -> &'s mut System {
    let (log, line) = (log.clone(), name.to_owned());
    systems
        .add(stage, move |_: &mut World| {
            log.borrow_mut().push(line.clone());
        })
        .named(name)
}
fn build_error(add: impl FnOnce(&mut Scheduler)) -> String {
    let mut scheduler = Scheduler::default();
    add(&mut scheduler);
    message(scheduler.build())
}
fn order_of(add: impl FnOnce(&mut Scheduler)) -> Vec<String> {
    let mut scheduler = Scheduler::default();
    add(&mut scheduler);
    scheduler.build().unwrap();
    order(&scheduler, PrePhysics)
}
fn order(scheduler: &Scheduler, stage: SystemStage) -> Vec<String> {
    scheduler
        .stage_order(stage)
        .into_iter()
        .map(str::to_owned)
        .collect()
}

use SystemStage::{
    Animation, Extract, FrameUpdate, Gameplay, Input, Physics, PostPhysics, PrePhysics,
};

#[test]
fn after_and_before_decide_and_ties_keep_the_order_of_registration() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    logging(&mut scheduler, &log, "game.c", PrePhysics).after("game.a");
    logging(&mut scheduler, &log, "game.b", PrePhysics);
    logging(&mut scheduler, &log, "game.a", PrePhysics);
    logging(&mut scheduler, &log, "game.d", PrePhysics).before("game.b");
    logging(&mut scheduler, &log, "engine.input", Input).before("game.c");
    logging(&mut scheduler, &log, "engine.anim", Animation).after("game.d");
    scheduler.build().unwrap();
    assert!(scheduler.is_built());
    assert_eq!(
        scheduler.stage_order(PrePhysics),
        ["game.a", "game.c", "game.d", "game.b"]
    );
    let mut world = World::new(1);
    for stage in [Input, PrePhysics, Animation] {
        scheduler.run_stage(stage, &mut world).unwrap();
    }
    assert_eq!(
        *log.borrow(),
        [
            "engine.input",
            "game.a",
            "game.c",
            "game.d",
            "game.b",
            "engine.anim"
        ]
    );
}

#[test]
fn a_tick_system_stops_in_a_pause_unless_it_says_it_runs_on() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    logging(&mut scheduler, &log, "play", Gameplay);
    logging(&mut scheduler, &log, "menu", Gameplay).in_pause(WhilePaused::RunsInGamePause);
    logging(&mut scheduler, &log, "sync", Gameplay).in_pause(WhilePaused::RunsInAnyPause);
    logging(&mut scheduler, &log, "draw", Extract);
    let mut world = World::new(1);
    let mut run_with = |time: FixedTime| {
        world.set_resource(time);
        scheduler.run_stage(Gameplay, &mut world).unwrap();
        scheduler.run_stage(Extract, &mut world).unwrap();
        log.take()
    };
    assert_eq!(
        run_with(FixedTime::default()),
        ["play", "menu", "sync", "draw"]
    );
    let paused = FixedTime {
        delta_sec: 0.0,
        ..FixedTime::default()
    };
    assert_eq!(
        run_with(FixedTime {
            pause: TimePause::ByGame,
            ..paused
        }),
        ["menu", "sync", "draw"]
    );
    let held = FixedTime {
        pause: TimePause::ByTools,
        ..paused
    };
    assert_eq!(run_with(held), ["sync", "draw"]);
}

#[test]
fn invalid_registrations_do_not_build() {
    let log = Log::default();
    let error = build_error(|systems| {
        logging(systems, &log, "a.one", Input);
        logging(systems, &log, "a.one", Animation);
    });
    assert!(error.contains("two systems are named 'a.one'"), "{error}");
    let closure = build_error(|systems| {
        systems.add(Input, |_: &mut World| {});
    });
    assert!(
        closure.contains("Input is a closure without a name"),
        "{closure}"
    );
    let paused_frame = build_error(|systems| {
        logging(systems, &log, "a.draw", Extract).in_pause(WhilePaused::RunsInAnyPause);
    });
    assert!(paused_frame.contains("leave in_pause out"));
    let shared = build_error(|systems| {
        systems
            .add(Input, |_: Query<&Transform>, _: Query<&mut Transform>| {})
            .named("a.twice");
    });
    assert!(shared.contains("two parameters for Transform"), "{shared}");
    let flush = build_error(|systems| {
        systems.add_sync_point("test.render_flush", FrameUpdate);
    });
    assert!(flush.contains("does not change structure"));
}

fn stop_clock(mut clock: ResMut<StepClock>) {
    clock.ticks = 0;
}
fn hold_clock(mut clock: ResMut<StepClock>) {
    clock.ticks = 1;
}
#[derive(SystemParam)]
struct Clocks<'w> {
    clock: ResMut<'w, StepClock>,
    places: Query<'w, (&'static Transform, Option<&'static mut Camera>)>,
}
fn use_clocks(mut clocks: Clocks) {
    clocks.clock.ticks += clocks.places.iter().count() as u64;
}

#[test]
fn a_function_gives_the_system_its_name() {
    let mut scheduler = Scheduler::default();
    scheduler
        .add(Input, stop_clock)
        .after(hold_clock)
        .before(use_clocks);
    scheduler.add(Input, hold_clock).before(use_clocks);
    scheduler.add(Input, use_clocks);
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(Input),
        ["all.hold_clock", "all.stop_clock", "all.use_clocks"]
    );
    let state = scheduler.inspect();
    let used = &state["stages"]["Input"][2];
    assert_eq!(used["reads"].to_compact_text(), r#"["Transform"]"#);
    assert_eq!(
        used["writes"].to_compact_text(),
        r#"["StepClock","Camera"]"#
    );
}

#[test]
fn a_function_is_found_under_another_name_when_it_was_added_once() {
    let mut scheduler = Scheduler::default();
    scheduler.add(Input, stop_clock).after(hold_clock);
    scheduler.add(Input, hold_clock).named("game.hold_clock");
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(Input),
        ["game.hold_clock", "all.stop_clock"]
    );
    scheduler.add(Input, hold_clock).named("game.hold_again");
    assert!(message(scheduler.build()).contains("unknown system 'all.hold_clock'"));
}

#[test]
fn a_schedule_that_does_not_build_runs_nothing() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    logging(&mut scheduler, &log, "a.one", Input).after("a.typo");
    assert!(message(scheduler.build()).contains("a.typo"));
    let error = message(scheduler.run_stage(Input, &mut World::new(1)));
    assert!(error.contains("the system schedule does not build") && error.contains("a.typo"));
    assert!(log.borrow().is_empty());
    assert!(
        scheduler
            .inspect()
            .str_or("build_error", "")
            .contains("a.typo")
    );

    let error = build_error(|systems| {
        logging(systems, &log, "a.early", Input).after("a.late");
        logging(systems, &log, "a.late", Animation);
    });
    assert!(error.contains("later stage"));
    let error = build_error(|systems| {
        logging(systems, &log, "a.x", Physics).after("a.y");
        logging(systems, &log, "a.y", Physics).after("a.x");
        logging(systems, &log, "a.free", Physics);
    });
    assert!(error.contains("cycle") && !error.contains("a.free"));
    assert!(
        error.contains("'a.y' -> 'a.x' (after in a.x) -> 'a.y' (after in a.y)"),
        "{error}"
    );
    build_error(|systems| {
        logging(systems, &log, "a.self", Input).before("a.self");
    });
}

#[test]
fn a_built_scheduler_tells_its_systems_and_how_often_they_ran() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    for name in ["engine.one", "game.one"] {
        logging(&mut scheduler, &log, name, Input);
    }
    assert!(!scheduler.is_built());
    scheduler.run_stage(Input, &mut World::new(1)).unwrap();
    assert_eq!(*log.borrow(), ["engine.one", "game.one"]);
    assert_eq!(scheduler.stage_order(Input), ["engine.one", "game.one"]);
    let state = scheduler.inspect();
    assert_eq!(
        (&state["built"], &state["system_count"]),
        (&Json::from(true), &Json::from(2))
    );
    let stages = &state["stages"];
    let of_input = &stages["Input"];
    assert_eq!(
        (of_input.elements().len(), of_input[0].str_or("name", "")),
        (2, "engine.one")
    );
    assert_eq!(of_input[0]["run_count"].as_i32(), Some(1));
    assert!(stages["Animation"].is_empty());
}

#[test]
fn systems_read_and_write_components_and_resources() {
    fn tick(mut clock: ResMut<StepClock>, time: Res<FixedTime>) {
        clock.ticks += 1;
        clock.elapsed_sec += f64::from(time.delta_sec);
    }
    fn follow(clock: Res<StepClock>, mut transforms: Query<&mut Transform>) {
        for mut transform in &mut transforms {
            transform.edit(|place| place.position.x = clock.ticks as f64);
        }
    }
    let mut world = World::new(1);
    let mover = world.spawn("Mover");
    world.insert(mover, Transform::default());
    world.set_resource(StepClock::default());
    world.set_resource(FixedTime {
        delta_sec: 0.5,
        ..FixedTime::default()
    });
    let mut scheduler = Scheduler::default();
    scheduler.add(PrePhysics, follow).named("game.move");
    scheduler.add(PrePhysics, tick).named("engine.clock");
    (0..3).for_each(|_| scheduler.run_stage(PrePhysics, &mut world).unwrap());
    assert_eq!(world.expect::<Transform>(mover).position.x, 3.0);
    let clock = world.resource::<StepClock>().unwrap();
    assert_eq!((clock.ticks, clock.elapsed_sec), (3, 1.5));
    world.clear();
    assert!(world.resource::<StepClock>().is_some());
    world.remove_resource::<StepClock>();
    assert!(world.resource::<StepClock>().is_none());
}

#[test]
fn requests_arrive_in_the_order_they_were_sent() {
    let mut world = World::new(1);
    world.register_request::<PlayOnceRequest>();
    let taken = Rc::new(RefCell::new(Vec::new()));
    let seen = taken.clone();
    let mut scheduler = Scheduler::default();
    let take = move |mut taker: Taker<PlayOnceRequest>| {
        seen.borrow_mut()
            .extend(taker.take().iter().map(|request| request.value));
    };
    let send =
        |value| move |mut sender: Sender<PlayOnceRequest>| sender.send(PlayOnceRequest { value });
    scheduler.add(PrePhysics, take).named("engine.take");
    scheduler.add(PrePhysics, send(1)).named("game.send");
    scheduler.add(PostPhysics, send(2)).named("game.late_send");
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(PrePhysics),
        ["game.send", "engine.take"]
    );
    for _ in 0..2 {
        scheduler.run_stage(PrePhysics, &mut world).unwrap();
        scheduler.run_stage(PostPhysics, &mut world).unwrap();
        assert_eq!(world.end_request_tick(), [] as [(&str, usize); 0]);
    }
    assert_eq!(*taken.borrow(), [1, 2, 1]);
    assert_eq!(world.take_requests::<PlayOnceRequest>().len(), 1);
    world.send_request(PlayOnceRequest { value: 3 });
    world.clear();
    assert!(world.take_requests::<PlayOnceRequest>().is_empty());

    scheduler
        .add(Physics, |_: Taker<PlayOnceRequest>| {})
        .named("engine.take_too");
    assert!(
        message(scheduler.build()).contains("taken by both 'engine.take' and 'engine.take_too'")
    );
}

#[test]
fn requests_are_sent_by_name_and_dropped_when_nobody_took_them_for_a_tick() {
    let mut world = World::new(1);
    let send = |world: &mut World, fields| world.send_request_json("PlayOnceRequest", &fields);
    fails(
        send(&mut world, json_object! { "value": 1 }),
        ErrorCode::NotFound,
        "PlayOnceRequest",
    );
    world.register_request::<PlayOnceRequest>();
    assert!(
        world
            .request_types()
            .iter()
            .any(|info| info.name == "PlayOnceRequest")
    );
    send(&mut world, json_object! { "value": 4 }).unwrap();
    fails(
        send(&mut world, json_object! { "count": 4 }),
        ErrorCode::InvalidData,
        "count",
    );
    world.send_request(PlayOnceRequest { value: 5 });
    assert_eq!(world.end_request_tick(), [] as [(&str, usize); 0]);
    world.send_request(PlayOnceRequest { value: 6 });
    assert_eq!(world.end_request_tick(), [("PlayOnceRequest", 2)]);
    let left: Vec<_> = world
        .take_requests::<PlayOnceRequest>()
        .iter()
        .map(|request| request.value)
        .collect();
    assert_eq!(left, [6]);
    assert_eq!(world.end_request_tick(), [] as [(&str, usize); 0]);
}

#[test]
fn messages_are_read_by_name() {
    let mut world = World::new(1);
    assert!(world.messages_to_json("BumpMessage").is_err());
    world.register_message::<BumpMessage>();
    assert!(
        world
            .message_types()
            .iter()
            .any(|info| info.name == "BumpMessage")
    );
    assert!(
        world
            .request_types()
            .iter()
            .all(|info| info.name != "BumpMessage")
    );
    world.write_message(BumpMessage { strength: 2 });
    let this_tick = world.messages_to_json("BumpMessage").unwrap();
    assert_eq!(
        (
            this_tick.elements().len(),
            this_tick[0]["strength"].as_i64()
        ),
        (1, Some(2))
    );
    world.clear_messages();
    assert!(world.messages::<BumpMessage>().is_empty());
}

#[test]
fn the_tie_order_seed_shuffles_only_systems_without_an_order() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    for letter in "abcdefg".chars() {
        logging(&mut scheduler, &log, &format!("game.{letter}"), PrePhysics);
    }
    logging(&mut scheduler, &log, "game.last", PrePhysics).after("game.a");
    logging(&mut scheduler, &log, "game.first", PrePhysics).before("game.g");
    let mut order_with = |seed| {
        scheduler.set_tie_order_seed(None);
        scheduler.set_tie_order_seed(seed);
        scheduler.build().unwrap();
        order(&scheduler, PrePhysics)
    };
    let registered = order_with(None);
    let mut any_reordered = false;
    for seed in 1..=4 {
        let shuffled = order_with(Some(seed));
        let at = |name: &str| shuffled.iter().position(|found| found == name).unwrap();
        assert!(shuffled.len() == registered.len() && at("game.a") < at("game.last"));
        assert!(at("game.first") < at("game.g"));
        any_reordered |= shuffled != registered;
        assert_eq!(order_with(Some(seed)), shuffled);
    }
    assert!(any_reordered);
    assert_eq!(order_with(None), registered);
}

#[test]
fn readers_of_a_message_run_after_its_writers() {
    let mut world = World::new(1);
    world.register_message::<BumpMessage>();
    let seen = Rc::new(RefCell::new(Vec::new()));
    let counts = seen.clone();
    let read = move |bumps: Messages<BumpMessage>| counts.borrow_mut().push(bumps.len());
    let mut scheduler = Scheduler::default();
    scheduler.add(PostPhysics, read).named("game.reader");
    let write = |mut bumps: MessageWriter<BumpMessage>| bumps.write(BumpMessage { strength: 2 });
    scheduler.add(PostPhysics, write).named("engine.writer");
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(PostPhysics),
        ["engine.writer", "game.reader"]
    );
    for _ in 0..2 {
        world.clear_messages();
        scheduler.run_stage(PostPhysics, &mut world).unwrap();
    }
    assert_eq!(*seen.borrow(), [1, 1]);
    scheduler
        .add(PrePhysics, |_: Messages<BumpMessage>| {})
        .named("game.early_reader");
    let error = message(scheduler.build());
    assert!(error.contains("game.early_reader") && error.contains("BumpMessage"));
}

/// A system that only declares what it reads and writes.
fn with<'s>(
    systems: &'s mut Scheduler,
    name: &str,
    reads: &[&'static str],
    writes: &[&'static str],
) -> &'s mut System {
    in_stage(systems, PrePhysics, name, reads, writes)
}
fn in_stage<'s>(
    systems: &'s mut Scheduler,
    stage: SystemStage,
    name: &str,
    reads: &[&'static str],
    writes: &[&'static str],
) -> &'s mut System {
    let system = systems.add(stage, |_: &mut World| {}).named(name);
    let access: &mut Access = &mut system.access;
    let is_message = |name: &str| name.ends_with("Message");
    reads.iter().for_each(|name| {
        if is_message(name) {
            access.read_message(name);
        } else {
            access.read(Accessed::Component(name));
        }
    });
    writes.iter().for_each(|name| {
        if is_message(name) {
            access.write_message(name);
        } else {
            access.write(Accessed::Component(name));
        }
    });
    system
}
const CLOCK: &[&str] = &["StepClock"];
const BUMP: &[&str] = &["BumpMessage"];
const OTHER: &[&str] = &["Transform"];
const THIRD: &[&str] = &["Camera"];

#[test]
fn a_reader_runs_after_the_writer_unless_it_says_before() {
    let mut scheduler = Scheduler::default();
    with(&mut scheduler, "game.look", CLOCK, &[]);
    with(&mut scheduler, "game.move", &[], CLOCK);
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(PrePhysics),
        ["game.move", "game.look"]
    );
    let state = scheduler.inspect();
    let runs_after = &state["stages"]["PrePhysics"][1]["runs_after"];
    assert_eq!(
        *runs_after,
        Json::Array(vec![
            json_object! { "system": "game.move", "because": "reads StepClock" }
        ])
    );

    assert_eq!(
        order_of(|systems| {
            with(systems, "game.move", &[], CLOCK);
            with(systems, "game.look", CLOCK, &[]).before("game.move");
        }),
        ["game.look", "game.move"]
    );
}

#[test]
fn shared_data_without_an_order_does_not_build() {
    let error = build_error(|systems| {
        with(systems, "game.move", BUMP, CLOCK);
        with(systems, "game.look", CLOCK, OTHER);
        with(systems, "game.turn", OTHER, CLOCK);
    });
    assert!(error.contains("'game.look' and 'game.turn'"), "{error}");
    assert!(error.contains("each reads what the other writes"));

    let error = build_error(|systems| {
        with(systems, "game.a", CLOCK, OTHER);
        with(systems, "game.b", OTHER, THIRD);
        with(systems, "game.c", THIRD, CLOCK);
    });
    assert!(
        error.contains("ordering cycle in stage PrePhysics"),
        "{error}"
    );
    assert!(
        error.contains("(reads StepClock)") && error.contains("add .before"),
        "{error}"
    );

    let mut scheduler = Scheduler::default();
    with(&mut scheduler, "game.move", &[], CLOCK);
    with(&mut scheduler, "game.push", &[], CLOCK);
    assert_eq!(
        message(scheduler.build()),
        "systems 'game.move' and 'game.push' (PrePhysics) have no order, but both write StepClock: add \
         .after(...) or .before(...) to one of them"
    );
    assert!(!scheduler.is_built());
    in_stage(&mut scheduler, PostPhysics, "game.hit", &[], BUMP);
    in_stage(&mut scheduler, PostPhysics, "game.fall", &[], BUMP);
    let error = message(scheduler.build());
    assert!(
        error.contains("'game.move' and 'game.push'")
            && error.contains("'game.hit' and 'game.fall'")
    );
}

#[test]
fn some_systems_need_no_order() {
    order_of(|systems| {
        with(systems, "game.move", &[], CLOCK);
        with(systems, "game.between", &[], &[]).after("game.move");
        with(systems, "game.push", &[], CLOCK).after("game.between");
    });
    order_of(|systems| {
        with(systems, "game.listen", BUMP, &[]);
        with(systems, "game.hit", &[], BUMP);
    });
    order_of(|systems| {
        with(systems, "game.look", CLOCK, &[]);
        with(systems, "game.listen", CLOCK, &[]);
        in_stage(systems, PostPhysics, "game.move", &[], CLOCK);
    });

    let mut scheduler = Scheduler::default();
    with(&mut scheduler, "game.open", &[], CLOCK).only_in("Door", ["Open"], |_| true);
    with(&mut scheduler, "game.shut", &[], CLOCK).only_in("Door", ["Shut"], |_| true);
    scheduler.build().unwrap();
    with(&mut scheduler, "game.shut_too", &[], CLOCK).only_in("Door", ["Shut"], |_| true);
    let error = message(scheduler.build());
    assert!(error.contains("'game.shut' and 'game.shut_too'") && !error.contains("game.open"));

    let mut scheduler = Scheduler::default();
    with(&mut scheduler, "game.open", &[], CLOCK).only_in("Door", ["Open"], |_| true);
    with(&mut scheduler, "game.move", &[], CLOCK).only_in("Door", ["Opening", "Shut"], |_| true);
    scheduler.build().unwrap();
    with(&mut scheduler, "game.creak", &[], CLOCK).only_in("Door", ["Opening", "Open"], |_| true);
    let error = message(scheduler.build());
    assert!(error.contains("game.creak"), "{error}");
}

#[test]
fn sync_points_apply_the_commands() {
    let mut world = World::new(1);
    let [early, late, framed] = ["Early", "Late", "Framed"].map(|name| world.spawn(name));
    let mut scheduler = Scheduler::default();
    scheduler.add_sync_point("test.flush", PrePhysics);
    let queue = move |world: &mut World| world.commands().despawn(early);
    scheduler
        .add(PrePhysics, queue)
        .named("test.queue")
        .before("test.flush");
    let seen = Rc::new(Cell::new((false, false)));
    let kept = seen.clone();
    let read = move |world: &mut World| {
        world.commands().despawn(late);
        kept.set((
            !world.entities().is_alive(early),
            world.entities().is_alive(late),
        ));
    };
    scheduler
        .add(PrePhysics, read)
        .named("test.reader")
        .after("test.flush");
    scheduler.run_stage(PrePhysics, &mut world).unwrap();
    assert_eq!(seen.get(), (true, true));
    assert!(!world.entities().is_alive(late));
    world.commands().despawn(framed);
    world.apply_commands();
    assert!(!world.entities().is_alive(framed));

    let state = scheduler.inspect();
    let expected = [
        "frame_start",
        "Input.end",
        "test.flush",
        "PrePhysics.end",
        "Physics.end",
        "PostPhysics.end",
        "Gameplay.end",
        "Animation.end",
        "StateTransition.end",
    ];
    assert_eq!(state["sync_points"], Json::from(expected.to_vec()));
    assert_eq!(
        state["stages"]["PrePhysics"][1]["sync_point"],
        Json::from(true)
    );
}

/// The stages of another kind of world.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, NamedEnum)]
enum PanelStage {
    #[default]
    Layout,
    Draw,
}
impl Stage for PanelStage {
    fn rules(self) -> StageRules {
        StageRules {
            on_fixed_tick: false,
            changes_structure: true,
        }
    }
}

#[test]
fn another_kind_of_world_has_stages_of_its_own() {
    let mut world = World::new(1);
    let panel = world.spawn("Panel");
    world.insert(panel, Transform::default());
    let mut scheduler = Scheduler::<PanelStage>::default();
    let runs = Rc::new(Cell::new(0));
    let counted = runs.clone();
    let count = move |panels: Query<&Transform>| counted.set(panels.iter().count());
    scheduler
        .add(PanelStage::Layout, count)
        .named("panel.count");
    scheduler.add_sync_point("panel.flush", PanelStage::Draw);
    let spawn = move |world: &mut World| {
        world.commands().despawn(panel);
        world.spawn("Popup");
    };
    scheduler
        .add(PanelStage::Draw, spawn)
        .named("panel.spawn")
        .before("panel.flush");
    scheduler.run_stage(PanelStage::Layout, &mut world).unwrap();
    scheduler.run_stage(PanelStage::Draw, &mut world).unwrap();
    assert_eq!(runs.get(), 1);
    assert!(!world.entities().is_alive(panel));
    assert_eq!(
        scheduler.stage_order(PanelStage::Draw),
        ["panel.spawn", "panel.flush"]
    );
    let state = scheduler.inspect();
    assert!(state["stages"].contains("Layout") && state["stages"]["Draw"].elements().len() == 2);
}

#[test]
fn a_system_that_writes_only_its_own_kind_of_entity_orders_itself() {
    fn camera(systems: &mut Scheduler, order: ScopeOrder) -> &mut System {
        with(systems, "engine.camera", THIRD, OTHER).writes_only_with::<Camera>(order)
    }
    fn mover(systems: &mut Scheduler) -> &mut System {
        with(systems, "game.move", &[], OTHER)
    }
    let mut scheduler = Scheduler::default();
    camera(&mut scheduler, ScopeOrder::AfterOthers);
    mover(&mut scheduler);
    scheduler.build().unwrap();
    assert_eq!(
        scheduler.stage_order(PrePhysics),
        ["game.move", "engine.camera"]
    );
    let state = scheduler.inspect();
    let runs_after = &state["stages"]["PrePhysics"][1]["runs_after"];
    assert_eq!(runs_after.elements().len(), 1);
    assert_eq!(
        runs_after[0].str_or("because", ""),
        "'engine.camera' writes Transform only with Camera"
    );

    let camera_first = ["engine.camera", "game.move"];
    assert_eq!(
        order_of(|systems| {
            mover(systems);
            camera(systems, ScopeOrder::BeforeOthers);
        }),
        camera_first
    );
    assert_eq!(
        order_of(|systems| {
            camera(systems, ScopeOrder::AfterOthers);
            mover(systems).after("engine.camera");
        }),
        camera_first
    );
    let error = build_error(|systems| {
        camera(systems, ScopeOrder::AfterOthers);
        with(systems, "game.shake", THIRD, OTHER);
    });
    assert!(
        error.contains("'engine.camera' and 'game.shake'")
            && error.contains("both write Transform")
    );
}

#[derive(Clone, plana_world::Resource)]
struct Order(Log);
mod doors {
    use super::Order;
    use plana_world::world::params::Res;
    pub fn move_parts(order: Res<Order>) {
        order.0.borrow_mut().push("doors".to_owned());
    }
}
mod lifts {
    use super::Order;
    use plana_world::world::params::Res;
    pub fn move_parts(order: Res<Order>) {
        order.0.borrow_mut().push("lifts".to_owned());
    }
}
fn ring_bell(order: Res<Order>) {
    order.0.borrow_mut().push("bell".to_owned());
}

#[test]
fn after_a_function_means_that_function_and_no_namesake() {
    let log = Log::default();
    let mut world = World::new(1);
    world.set_resource(Order(log.clone()));
    let mut scheduler = Scheduler::default();
    let stage = SystemStage::PrePhysics;
    scheduler.add(stage, ring_bell).after(lifts::move_parts);
    scheduler.add(stage, doors::move_parts);
    scheduler
        .add(stage, lifts::move_parts)
        .named("all.move_lifts");
    scheduler.build().unwrap();
    scheduler.run_stage(stage, &mut world).unwrap();
    let order = log.borrow();
    let at = |name| order.iter().position(|ran| *ran == name).unwrap();
    assert!(at("lifts") < at("bell"), "{order:?}");
}

#[test]
fn a_system_that_resets_a_component_runs_before_those_that_write_it() {
    let order = order_of(|systems| {
        with(systems, "game.steer", &[], OTHER);
        with(systems, "engine.forget", &[], OTHER).before_writers_of::<Transform>();
    });
    assert_eq!(order, ["engine.forget", "game.steer"]);
}

#[derive(Clone, Debug, Reflect, ViewModel)]
struct ClockViewModel {
    ticks: u32,
}
fn clock_view_model(clock: Res<StepClock>) -> ClockViewModel {
    ClockViewModel {
        ticks: clock.ticks as u32,
    }
}

fn look_at_the_clock(world: &mut World) {
    world.view::<ClockViewModel>();
}

#[test]
#[should_panic(expected = "a system asked for 'ClockViewModel'")]
fn a_system_that_takes_the_whole_world_makes_no_view_model() {
    let mut world = World::new(1);
    world.set_resource(StepClock::default());
    world.register_view_model(clock_view_model);
    assert_eq!(world.view::<ClockViewModel>().unwrap().ticks, 0);
    let mut scheduler = Scheduler::default();
    scheduler.add(SystemStage::Gameplay, look_at_the_clock);
    scheduler
        .run_stage(SystemStage::Gameplay, &mut world)
        .unwrap();
}
