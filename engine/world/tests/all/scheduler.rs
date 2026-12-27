use std::cell::{Cell, RefCell};
use std::rc::Rc;

use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_world::components::{Camera, Transform};
use plana_world::scheduler::Scheduler;
use plana_world::system::{Access, ScopeOrder, Stage, StageRules, System, SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::view::{Comp, CompMut, each};
use plana_world::world::params::{MessageWriter, Messages, Res, ResMut, Sender, Taker};
use plana_world::world::{Message, Request, World};
use plana_world::{NamedEnum, Reflect, resource};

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

#[derive(Clone, Default)]
struct StepClock {
    ticks: u64,
    elapsed_sec: f64,
}
resource!(StepClock, "StepClock");

type Log = Rc<RefCell<Vec<String>>>;

fn logging(log: &Log, name: &str, stage: SystemStage) -> System {
    let (log, line) = (log.clone(), name.to_owned());
    System::exclusive(name, stage, move |_| log.borrow_mut().push(line.clone()))
}
fn build_error(systems: Vec<System>) -> String {
    let mut scheduler = Scheduler::default();
    scheduler.add_all(systems).unwrap();
    message(scheduler.build())
}
fn order_of(systems: Vec<System>) -> Vec<String> {
    let stage = systems[0].stage;
    let mut scheduler = Scheduler::default();
    scheduler.add_all(systems).unwrap();
    scheduler.build().unwrap();
    order(&scheduler, stage)
}
fn order(scheduler: &Scheduler, stage: SystemStage) -> Vec<String> {
    scheduler.stage_order(stage).into_iter().map(str::to_owned).collect()
}

use SystemStage::{Animation, Extract, FrameUpdate, Gameplay, Input, Physics, PostPhysics, PrePhysics};

#[test]
fn after_and_before_decide_and_ties_keep_the_order_of_registration() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    let system = |name, stage| logging(&log, name, stage);
    scheduler
        .add_all([
            system("game.c", PrePhysics).after("game.a"),
            system("game.b", PrePhysics),
            system("game.a", PrePhysics),
            system("game.d", PrePhysics).before("game.b"),
            system("engine.input", Input).before("game.c"),
            system("engine.anim", Animation).after("game.d"),
        ])
        .unwrap();
    scheduler.build().unwrap();
    assert!(scheduler.is_built());
    assert_eq!(scheduler.stage_order(PrePhysics), ["game.a", "game.c", "game.d", "game.b"]);
    let mut world = World::new(1);
    for stage in [Input, PrePhysics, Animation] {
        scheduler.run_stage(stage, &mut world).unwrap();
    }
    assert_eq!(*log.borrow(), ["engine.input", "game.a", "game.c", "game.d", "game.b", "engine.anim"]);
}

#[test]
fn a_tick_system_stops_in_a_pause_unless_it_says_it_runs_on() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    scheduler
        .add_all([
            logging(&log, "play", Gameplay),
            logging(&log, "menu", Gameplay).in_pause(WhilePaused::RunsInGamePause),
            logging(&log, "sync", Gameplay).in_pause(WhilePaused::RunsInAnyPause),
            logging(&log, "draw", Extract),
        ])
        .unwrap();
    let mut world = World::new(1);
    let mut run_with = |time: FixedTime| {
        world.set_resource(time);
        scheduler.run_stage(Gameplay, &mut world).unwrap();
        scheduler.run_stage(Extract, &mut world).unwrap();
        log.take()
    };
    assert_eq!(run_with(FixedTime::default()), ["play", "menu", "sync", "draw"]);
    let paused = FixedTime { delta_sec: 0.0, ..FixedTime::default() };
    assert_eq!(run_with(FixedTime { paused_by_game: true, ..paused.clone() }), ["menu", "sync", "draw"]);
    assert_eq!(run_with(paused), ["sync", "draw"]);
}

#[test]
fn invalid_registrations_are_refused() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    scheduler.add(logging(&log, "a.one", Input)).unwrap();
    assert!(message(scheduler.add(logging(&log, "a.one", Animation))).contains("already registered"));
    assert!(scheduler.add(logging(&log, "", Input)).is_err());
    let paused_frame = logging(&log, "a.draw", Extract).in_pause(WhilePaused::RunsInAnyPause);
    assert!(message(scheduler.add(paused_frame)).contains("leave in_pause out"));
    assert_eq!(scheduler.len(), 1);
}

#[test]
fn a_schedule_that_does_not_build_runs_nothing() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    scheduler.add(logging(&log, "a.one", Input).after("a.typo")).unwrap();
    assert!(message(scheduler.build()).contains("a.typo"));
    let error = message(scheduler.run_stage(Input, &mut World::new(1)));
    assert!(error.contains("the system schedule does not build") && error.contains("a.typo"));
    assert!(log.borrow().is_empty());
    assert!(scheduler.inspect().str_or("BuildError", "").contains("a.typo"));

    let system = |name, stage| logging(&log, name, stage);
    let error = build_error(vec![system("a.early", Input).after("a.late"), system("a.late", Animation)]);
    assert!(error.contains("later stage"));
    let error = build_error(vec![
        system("a.x", Physics).after("a.y"),
        system("a.y", Physics).after("a.x"),
        system("a.free", Physics),
    ]);
    assert!(error.contains("cycle") && !error.contains("a.free"));
    assert!(error.contains("'a.y' -> 'a.x' (After in a.x) -> 'a.y' (After in a.y)"), "{error}");
    build_error(vec![system("a.self", Input).before("a.self")]);
}

#[test]
fn systems_are_switched_off_and_removed() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    scheduler.add_all(["engine.one", "game.one", "game.two"].map(|name| logging(&log, name, Input))).unwrap();
    assert!(scheduler.set_enabled("game.one", false) && !scheduler.is_enabled("game.one"));
    scheduler.run_stage(Input, &mut World::new(1)).unwrap();
    assert_eq!(*log.borrow(), ["engine.one", "game.two"]);
    assert_eq!(scheduler.remove_with_prefix("game."), 2);
    assert!(!scheduler.is_built() && !scheduler.remove("game.one"));
    scheduler.build().unwrap();
    assert_eq!(scheduler.stage_order(Input), ["engine.one"]);
    let state = scheduler.inspect();
    assert_eq!((state.get("Built"), state.get("SystemCount")), (&Json::from(true), &Json::from(1)));
    let stages = state.get("Stages");
    let of_input = stages.get("Input");
    assert_eq!((of_input.elements().len(), of_input.at(0).str_or("Name", "")), (1, "engine.one"));
    assert_eq!(of_input.at(0).get("RunCount").as_i32(), Some(1));
    assert!(stages.get("Animation").is_empty());
}

#[test]
fn systems_read_and_write_components_and_resources() {
    fn tick(mut clock: ResMut<StepClock>, time: Res<FixedTime>) {
        clock.ticks += 1;
        clock.elapsed_sec += f64::from(time.delta_sec);
    }
    fn follow(clock: Res<StepClock>, mut transforms: CompMut<Transform>) {
        each(&mut transforms, |_, mut transform| transform.edit(|place| place.position.x = clock.ticks as f64));
    }
    let mut world = World::new(1);
    let mover = world.spawn("Mover");
    world.insert(mover, Transform::default());
    world.set_resource(StepClock::default());
    world.set_resource(FixedTime { delta_sec: 0.5, ..FixedTime::default() });
    let mut scheduler = Scheduler::default();
    scheduler.add(System::new("game.move", PrePhysics, follow)).unwrap();
    scheduler.add(System::new("engine.clock", PrePhysics, tick)).unwrap();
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
        seen.borrow_mut().extend(taker.take().iter().map(|request| request.value));
    };
    let send = |value| move |mut sender: Sender<PlayOnceRequest>| sender.send(PlayOnceRequest { value });
    scheduler.add(System::new("engine.take", PrePhysics, take)).unwrap();
    scheduler.add(System::new("game.send", PrePhysics, send(1))).unwrap();
    scheduler.add(System::new("game.late_send", PostPhysics, send(2))).unwrap();
    scheduler.build().unwrap();
    assert_eq!(scheduler.stage_order(PrePhysics), ["game.send", "engine.take"]);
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

    scheduler.add(System::new("engine.take_too", Physics, |_: Taker<PlayOnceRequest>| {})).unwrap();
    assert!(message(scheduler.build()).contains("taken by both 'engine.take' and 'engine.take_too'"));
}

#[test]
fn requests_are_sent_by_name_and_dropped_when_nobody_took_them_for_a_tick() {
    let mut world = World::new(1);
    let send = |world: &mut World, fields| world.send_request_json("PlayOnceRequest", &fields);
    fails(send(&mut world, json_object! { "Value": 1 }), ErrorCode::NotFound, "PlayOnceRequest");
    world.register_request::<PlayOnceRequest>();
    assert!(world.request_types().iter().any(|info| info.name == "PlayOnceRequest"));
    send(&mut world, json_object! { "Value": 4 }).unwrap();
    fails(send(&mut world, json_object! { "Count": 4 }), ErrorCode::InvalidData, "Count");
    world.send_request(PlayOnceRequest { value: 5 });
    assert_eq!(world.end_request_tick(), [] as [(&str, usize); 0]);
    world.send_request(PlayOnceRequest { value: 6 });
    assert_eq!(world.end_request_tick(), [("PlayOnceRequest", 2)]);
    let left: Vec<_> = world.take_requests::<PlayOnceRequest>().iter().map(|request| request.value).collect();
    assert_eq!(left, [6]);
    assert_eq!(world.end_request_tick(), [] as [(&str, usize); 0]);
}

#[test]
fn messages_are_read_by_name() {
    let mut world = World::new(1);
    assert!(world.messages_to_json("BumpMessage").is_err());
    world.register_message::<BumpMessage>();
    assert!(world.message_types().iter().any(|info| info.name == "BumpMessage"));
    assert!(world.request_types().iter().all(|info| info.name != "BumpMessage"));
    world.write_message(BumpMessage { strength: 2 });
    let this_tick = world.messages_to_json("BumpMessage").unwrap();
    assert_eq!((this_tick.elements().len(), this_tick.at(0).get("Strength").as_i64()), (1, Some(2)));
    world.clear_messages();
    assert!(world.messages::<BumpMessage>().is_empty());
}

#[test]
fn the_tie_order_seed_shuffles_only_systems_without_an_order() {
    let log = Log::default();
    let mut scheduler = Scheduler::default();
    for letter in "abcdefg".chars() {
        scheduler.add(logging(&log, &format!("game.{letter}"), PrePhysics)).unwrap();
    }
    scheduler.add(logging(&log, "game.last", PrePhysics).after("game.a")).unwrap();
    scheduler.add(logging(&log, "game.first", PrePhysics).before("game.g")).unwrap();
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
    scheduler.add(System::new("game.reader", PostPhysics, read)).unwrap();
    let write = |mut bumps: MessageWriter<BumpMessage>| bumps.write(BumpMessage { strength: 2 });
    scheduler.add(System::new("engine.writer", PostPhysics, write)).unwrap();
    scheduler.build().unwrap();
    assert_eq!(scheduler.stage_order(PostPhysics), ["engine.writer", "game.reader"]);
    for _ in 0..2 {
        world.clear_messages();
        scheduler.run_stage(PostPhysics, &mut world).unwrap();
    }
    assert_eq!(*seen.borrow(), [1, 1]);
    scheduler.add(System::new("game.early_reader", PrePhysics, |_: Messages<BumpMessage>| {})).unwrap();
    let error = message(scheduler.build());
    assert!(error.contains("game.early_reader") && error.contains("BumpMessage"));
}

/// A system that only declares what it reads and writes.
fn with(name: &str, reads: &[&'static str], writes: &[&'static str]) -> System {
    let mut system = System::exclusive(name, PrePhysics, |_| {});
    let access: &mut Access = &mut system.access;
    let is_message = |name: &str| name.ends_with("Message");
    reads.iter().for_each(|name| if is_message(name) { access.read_message(name) } else { access.read(name) });
    writes.iter().for_each(|name| if is_message(name) { access.write_message(name) } else { access.write(name) });
    system
}
fn late(mut system: System) -> System {
    system.stage = PostPhysics;
    system
}
const CLOCK: &[&str] = &["StepClock"];
const BUMP: &[&str] = &["BumpMessage"];
const OTHER: &[&str] = &["Transform"];
const THIRD: &[&str] = &["Camera"];

#[test]
fn a_reader_runs_after_the_writer_unless_it_says_before() {
    let mut scheduler = Scheduler::default();
    scheduler.add_all([with("game.look", CLOCK, &[]), with("game.move", &[], CLOCK)]).unwrap();
    scheduler.build().unwrap();
    assert_eq!(scheduler.stage_order(PrePhysics), ["game.move", "game.look"]);
    let state = scheduler.inspect();
    let runs_after = state.get("Stages").get("PrePhysics").at(1).get("RunsAfter");
    assert_eq!(*runs_after, Json::Array(vec![json_object! { "System": "game.move", "Because": "reads StepClock" }]));

    let before = with("game.look", CLOCK, &[]).before("game.move");
    assert_eq!(order_of(vec![with("game.move", &[], CLOCK), before]), ["game.look", "game.move"]);
}

#[test]
fn shared_data_without_an_order_does_not_build() {
    let error = build_error(vec![
        with("game.move", BUMP, CLOCK),
        with("game.look", CLOCK, OTHER),
        with("game.turn", OTHER, CLOCK),
    ]);
    assert!(error.contains("'game.look' and 'game.turn'"), "{error}");
    assert!(error.contains("each reads what the other writes"));

    let error =
        build_error(vec![with("game.a", CLOCK, OTHER), with("game.b", OTHER, THIRD), with("game.c", THIRD, CLOCK)]);
    assert!(error.contains("ordering cycle in stage PrePhysics"), "{error}");
    assert!(error.contains("(reads StepClock)") && error.contains("add Before"), "{error}");

    let mut scheduler = Scheduler::default();
    scheduler.add_all([with("game.move", &[], CLOCK), with("game.push", &[], CLOCK)]).unwrap();
    assert_eq!(
        message(scheduler.build()),
        "systems 'game.move' and 'game.push' (PrePhysics) have no order, but both write StepClock: add After or \
         Before to one of them"
    );
    assert!(!scheduler.is_built());
    let late_hit = |name| late(with(name, &[], BUMP));
    scheduler.add_all([late_hit("game.hit"), late_hit("game.fall")]).unwrap();
    let error = message(scheduler.build());
    assert!(error.contains("'game.move' and 'game.push'") && error.contains("'game.hit' and 'game.fall'"));
}

#[test]
fn some_systems_need_no_order() {
    order_of(vec![
        with("game.move", &[], CLOCK),
        with("game.between", &[], &[]).after("game.move"),
        with("game.push", &[], CLOCK).after("game.between"),
    ]);
    order_of(vec![with("game.listen", BUMP, &[]), with("game.hit", &[], BUMP)]);
    let late = late(with("game.move", &[], CLOCK));
    order_of(vec![with("game.look", CLOCK, &[]), with("game.listen", CLOCK, &[]), late]);

    let mut scheduler = Scheduler::default();
    let in_case = |name, case| with(name, &[], CLOCK).only_in("door", case);
    scheduler.add_all([in_case("game.open", "open"), in_case("game.shut", "shut")]).unwrap();
    scheduler.build().unwrap();
    scheduler.add(in_case("game.shut_too", "shut")).unwrap();
    let error = message(scheduler.build());
    assert!(error.contains("'game.shut' and 'game.shut_too'") && !error.contains("game.open"));
}

#[test]
fn sync_points_apply_the_commands() {
    let mut world = World::new(1);
    let [early, late, framed] = ["Early", "Late", "Framed"].map(|name| world.spawn(name));
    let mut scheduler = Scheduler::default();
    assert!(message(scheduler.add_sync_point("test.render_flush", FrameUpdate)).contains("does not change structure"));
    scheduler.add_sync_point("test.flush", PrePhysics).unwrap();
    let queue = move |world: &mut World| world.commands().despawn(early);
    scheduler.add(System::exclusive("test.queue", PrePhysics, queue).before("test.flush")).unwrap();
    let seen = Rc::new(Cell::new((false, false)));
    let kept = seen.clone();
    let read = move |world: &mut World| {
        world.commands().despawn(late);
        kept.set((!world.entities().is_alive(early), world.entities().is_alive(late)));
    };
    scheduler.add(System::exclusive("test.reader", PrePhysics, read).after("test.flush")).unwrap();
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
    assert_eq!(*state.get("SyncPoints"), Json::from(expected.to_vec()));
    assert_eq!(*state.get("Stages").get("PrePhysics").at(1).get("SyncPoint"), Json::from(true));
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
        StageRules { on_fixed_tick: false, changes_structure: true }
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
    let count = move |panels: Comp<Transform>| counted.set(panels.iter().count());
    scheduler.add(System::new("panel.count", PanelStage::Layout, count)).unwrap();
    scheduler.add_sync_point("panel.flush", PanelStage::Draw).unwrap();
    let spawn = move |world: &mut World| {
        world.commands().despawn(panel);
        world.spawn("Popup");
    };
    scheduler.add(System::exclusive("panel.spawn", PanelStage::Draw, spawn).before("panel.flush")).unwrap();
    scheduler.run_stage(PanelStage::Layout, &mut world).unwrap();
    scheduler.run_stage(PanelStage::Draw, &mut world).unwrap();
    assert_eq!(runs.get(), 1);
    assert!(!world.entities().is_alive(panel));
    assert_eq!(scheduler.stage_order(PanelStage::Draw), ["panel.spawn", "panel.flush"]);
    let state = scheduler.inspect();
    assert!(state.get("Stages").contains("Layout") && state.get("Stages").get("Draw").elements().len() == 2);
}

#[test]
fn a_system_that_writes_only_its_own_kind_of_entity_orders_itself() {
    let camera = |order| with("engine.camera", THIRD, OTHER).writes_only_with::<Camera>(order);
    let mover = || with("game.move", &[], OTHER);
    let mut scheduler = Scheduler::default();
    scheduler.add_all([camera(ScopeOrder::AfterOthers), mover()]).unwrap();
    scheduler.build().unwrap();
    assert_eq!(scheduler.stage_order(PrePhysics), ["game.move", "engine.camera"]);
    let state = scheduler.inspect();
    let runs_after = state.get("Stages").get("PrePhysics").at(1).get("RunsAfter");
    assert_eq!(runs_after.elements().len(), 1);
    assert_eq!(runs_after.at(0).str_or("Because", ""), "'engine.camera' writes Transform only with Camera");

    let camera_first = ["engine.camera", "game.move"];
    assert_eq!(order_of(vec![mover(), camera(ScopeOrder::BeforeOthers)]), camera_first);
    assert_eq!(order_of(vec![camera(ScopeOrder::AfterOthers), mover().after("engine.camera")]), camera_first);
    let error = build_error(vec![camera(ScopeOrder::AfterOthers), with("game.shake", THIRD, OTHER)]);
    assert!(error.contains("'engine.camera' and 'game.shake'") && error.contains("both write Transform"));
}
