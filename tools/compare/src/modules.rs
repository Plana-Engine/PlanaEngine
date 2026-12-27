//! `plana_compare modules <game content> <commands> <out>`: the same commands as `cpp/modules.cpp`, one a line in, one
//! line of results out.

use std::collections::HashMap;
use std::fs::File;
use std::io::{BufRead, BufReader, BufWriter, Write};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::Path;
use std::rc::Rc;

use plana_core::asset_path::{ParticleEffectPath, PrefabPath};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::particle_playback::ParticlePlayback;
use plana_core::person_id::PersonId;
use plana_core::reflect::{FieldFilter, NamedEnum};
use plana_core::uuid::Uuid;
use plana_net::loopback::{LoopbackNetwork, LoopbackOptions};
use plana_net::{CloseReason, NetAddress, Session, SessionConfig, SessionState};
use plana_particles::simulation::Source;
use plana_particles::{Effect, Instances, Simulation, patch, sections};
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::files::Files;
use plana_platform::json_library::JsonDocument;
use plana_world::components::{Replicated, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::world::World;
use plana_world::{Component, Reflect, Resource};

use crate::fail;

fn number(json: &Json) -> f64 {
    json.as_f64().unwrap_or_default()
}
fn count(json: &Json) -> u32 {
    json.as_u32().unwrap_or_default()
}
fn text(json: &Json) -> &str {
    json.as_str().unwrap_or_default()
}

#[derive(Clone, Debug, Reflect, Component)]
struct Life {
    #[field(default = 100.0, range(0.0, 100.0), replicated)]
    points: f32,
    #[field(replicated(owner))]
    fatigue: f32,
    #[field(default = "calm".into(), replicated)]
    mood: String,
    only_here: i32,
}

#[derive(Clone, Debug, Reflect, Component)]
struct Burning {
    #[field(replicated)]
    lit_by: EntityRef,
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Score {
    #[field(replicated)]
    wave: u32,
}

struct Machine {
    world: World,
    session: Session,
    scene: String,
    has_crashed: bool,
}

impl Machine {
    fn new(session: Session, files: Rc<dyn Files>) -> Self {
        let mut world = World::new(1);
        world.register_component::<Life>();
        world.register_component::<Burning>();
        world.register_game_resource::<Score>();
        world.prefabs.files = Some(files);
        Self {
            world,
            session,
            scene: String::new(),
            has_crashed: false,
        }
    }

    fn load(&mut self, scene: &str, entities: u32) {
        scene.clone_into(&mut self.scene);
        self.world.clear();
        self.world.set_local_peer(self.session.local_peer());
        for number in 0..entities {
            self.spawn(&format!("{scene}/{number}"), number);
        }
        self.session.enter_scene(&mut self.world, scene);
    }
    fn spawn(&mut self, name: &str, x: u32) {
        let Some(entity) = self.world.spawn_with_uuid(name, Uuid::from_name(name)) else {
            return;
        };
        let transform = Transform {
            position: WorldPosition::new(x.into(), 0.0, 0.0),
            ..Transform::default()
        };
        self.world.insert(entity, transform);
        self.world.insert(entity, Life::default());
        self.world.insert(entity, Replicated::default());
    }
    fn at(&self, number: &Json) -> Option<EntityId> {
        let all = self.world.entities().all();
        let number = number.as_usize().unwrap_or(0);
        all.get(number.checked_rem(all.len())?).copied()
    }

    fn run(&mut self, op: &Json, entities: u32) {
        let argument = |index: usize| op.at(index);
        match text(argument(0)) {
            "load" => {
                if self.session.is_host() {
                    self.load(text(argument(1)), entities);
                }
            }
            "wave" => {
                if let Some(score) = self.world.resource_mut::<Score>() {
                    score.wave = count(argument(1));
                }
            }
            "spawn" => self.spawn(&format!("spawned/{}", count(argument(1))), 1),
            "crate" => {
                let path = PrefabPath::from_text("game://prefabs/crate.prefab.json");
                let commands = self.world.commands();
                commands.spawn_prefab(&path, SpawnOptions::default());
                self.world.apply_commands();
            }
            "close" => self.session.close(CloseReason::Left),
            "crash" => self.has_crashed = true,
            kind => {
                if let Some(entity) = self.at(argument(1)) {
                    self.change(kind, entity, op);
                }
            }
        }
    }

    fn change(&mut self, kind: &str, entity: EntityId, op: &Json) {
        let value = op.at(2);
        match kind {
            "move" => {
                if let Some(mut transform) = self.world.get_mut::<Transform>(entity) {
                    let place = |index: usize| number(op.at(index));
                    let position = WorldPosition::new(place(2), place(3), place(4));
                    transform.edit(|transform| transform.position = position);
                }
            }
            "give" => {
                if let Some(shared) = self.world.get_mut::<Replicated>(entity) {
                    shared.owner_peer = count(value);
                }
            }
            "despawn" => self.world.despawn(entity),
            "burn" => {
                if let Some(other) = self.at(value) {
                    let lit_by = self.world.entities().make_ref(other);
                    self.world.insert(entity, Burning { lit_by });
                }
            }
            "stop_burning" => self.world.remove::<Burning>(entity),
            "no_life" => self.world.remove::<Life>(entity),
            _ => {
                let Some(life) = self.world.get_mut::<Life>(entity) else {
                    return;
                };
                match kind {
                    "points" => life.points = number(value) as f32,
                    "fatigue" => life.fatigue = number(value) as f32,
                    "mood" => text(value).clone_into(&mut life.mood),
                    "only_here" => life.only_here = value.as_i32().unwrap_or_default(),
                    _ => unreachable!("{kind}"),
                }
            }
        }
    }

    fn show(&self) -> Json {
        let players = self.session.players().iter();
        let players: Vec<_> = players
            .map(|player| format!("{}:{}", player.person, player.peer))
            .collect();
        let entities = self.world.entities();
        let mut all = Json::object();
        for entity in entities.all() {
            let id = entities.uuid(entity).unwrap_or_default().to_string();
            all.set(&id, self.world.entity_to_json(entity, FieldFilter::All));
        }
        let mut shown = json_object! {
            "state": self.session.state().name(),
            "peer": self.session.local_peer(),
            "scene": self.scene.as_str(),
            "players": players,
            "resources": self.world.game_resources_to_json(FieldFilter::All),
            "entities": all,
        };
        if self.session.state() == SessionState::Closed
            && let Some(reason) = self.session.close_reason()
        {
            shown.set("closed", reason.name());
        }
        shown
    }
}

fn run_net(case: &Json, files: &Rc<dyn Files>) -> Json {
    const TICK_SEC: f64 = 1.0 / 60.0;
    Uuid::repeat_random();
    let line = case.get("line");
    let network = LoopbackNetwork::new(LoopbackOptions {
        latency_sec: number(line.get("latency")),
        jitter_sec: number(line.get("jitter")),
        loss_rate: number(line.get("loss")) as f32,
        duplicate_rate: number(line.get("duplicates")) as f32,
        seed: line.get("seed").as_u64().unwrap_or_default(),
    });
    let config = || SessionConfig {
        game_name: "compare".into(),
        ..SessionConfig::default()
    };
    let person = |number: u32| vec![PersonId(Uuid::from_name(&format!("person/{number}")))];
    let entities = count(case.get("entities"));
    let transport = network.make_transport();
    let host: NetAddress = transport.address();
    let session = Session::host(Box::new(transport), config(), person(0));
    let mut machines = vec![Machine::new(session, files.clone())];
    machines[0].load("town", entities);

    let mut ticks = Vec::new();
    for tick in case.get("ticks").elements() {
        for op in tick.elements() {
            if text(op.at(0)) == "join" {
                let transport = Box::new(network.make_transport());
                let session = Session::join(transport, host, config(), person(count(op.at(1))));
                machines.push(Machine::new(session, files.clone()));
            }
        }
        network.advance_time(TICK_SEC);
        for (index, machine) in machines.iter_mut().enumerate() {
            if machine.has_crashed {
                continue;
            }
            machine.session.receive(&machine.world, network.now_sec());
            if let Some(scene) = machine.session.take_scene_to_load() {
                machine.load(&scene, entities);
            }
            machine.session.begin_tick(&mut machine.world);
            for op in tick.elements() {
                if text(op.at(0)) == "do" && op.at(1).as_usize() == Some(index) {
                    machine.run(op.at(2), entities);
                }
            }
            machine.session.end_tick(&mut machine.world);
            machine.session.send(network.now_sec());
        }
        let shown: Vec<_> = machines.iter().map(Machine::show).collect();
        ticks.push(json_object! {
            "packets": network.sent_packets(), "bytes": network.sent_bytes(), "machines": shown,
        });
    }
    ticks.into()
}

fn show_effect(effect: &Effect) -> Json {
    let emitters: Vec<_> = effect
        .emitters
        .iter()
        .map(|emitter| {
            let mut emitter = emitter.clone();
            let mut shown = Json::object();
            for section in sections::list() {
                if !section.applies_to(emitter.render.kind()) {
                    continue;
                }
                let values = (section.values)(&mut emitter);
                let mut fields = Json::object();
                for (index, field) in section.info.fields.iter().enumerate() {
                    fields.set(field.key, values.read_field(index));
                }
                let name = match section.kind {
                    sections::SectionKind::Emitter | sections::SectionKind::Spawn => "",
                    _ => section.info.name,
                };
                shown.set(&format!("{:?}.{name}", section.kind), fields);
            }
            json_object! { "Name": emitter.name.as_str(), "Sections": shown }
        })
        .collect();
    json_object! {
        "MaxInstances": effect.max_instances, "CullDistanceM": effect.cull_distance_m,
        "GivesLight": effect.gives_light(), "Emitters": emitters,
    }
}

#[derive(Default)]
struct Stage {
    simulation: Simulation,
    instances: Instances,
    sources: Vec<Source>,
    added: u64,
}

impl Stage {
    fn run(&mut self, op: &Json, results: &mut Vec<Json>) {
        let argument = |index: usize| op.at(index);
        let path = |index: usize| ParticleEffectPath::from_text(text(argument(index)));
        let playback =
            |index: usize| ParticlePlayback::from_name(text(argument(index))).unwrap_or_default();
        let shown = |result: Result<()>| result.map_or_else(fail, |()| Json::from("ok"));
        match text(argument(0)) {
            "add" => {
                self.sources.push(Source {
                    entity: Uuid::from_seed(7, self.added),
                    effect_path: path(1),
                    playback: playback(2),
                    origin: WorldPosition::new(number(argument(3)), 0.0, 0.0),
                    ..Source::default()
                });
                self.added += 1;
            }
            "load" => {
                let effects = &mut self.simulation.effects;
                results.push(shown(effects.set_json(text(argument(1)), argument(2))));
            }
            "edit" => {
                let (path, root) = (text(argument(1)), argument(2));
                let edited = self.simulation.edit_effect(&mut self.instances, path, root);
                results.push(shown(edited));
            }
            "drop" => self.simulation.drop_drawn_particles(&mut self.instances),
            "clear" => self.instances.clear(),
            "counts" => {
                let counts: HashMap<_, _> = (1..60_u32)
                    .step_by(2)
                    .map(|key| (key.into(), key * 3))
                    .collect();
                self.instances.set_live_particle_counts(&counts);
            }
            kind => {
                if self.sources.is_empty() {
                    return;
                }
                let at = argument(1).as_usize().unwrap_or(0) % self.sources.len();
                let source = &mut self.sources[at];
                match kind {
                    "remove" => {
                        self.sources.remove(at);
                    }
                    "emitting" => source.emitting = argument(2).as_bool().unwrap_or_default(),
                    "burst" => source.requested_bursts = count(argument(2)),
                    "path" => source.effect_path = path(2),
                    "playback" => source.playback = playback(2),
                    _ => unreachable!("{kind}"),
                }
            }
        }
    }
}

fn play(case: &Json, files: &dyn Files) -> Json {
    let mut stage = Stage::default();
    let mut steps = Vec::new();
    for step in case.get("steps").elements() {
        let mut results = Vec::new();
        for op in step.get("ops").elements() {
            stage.run(op, &mut results);
        }
        let Stage {
            simulation,
            instances,
            sources,
            ..
        } = &mut stage;
        let delta = number(step.get("delta")) as f32;
        let ended = simulation.step(instances, sources, files, delta, delta == 0.0);
        let seen = sources.iter();
        let seen: Vec<Json> = seen
            .map(|source| {
                let has_ended = ended.contains(&source.entity);
                let played_sec = if has_ended { 0.0 } else { source.played_sec };
                Json::Array(vec![played_sec.into(), has_ended.into()])
            })
            .collect();
        for source in sources.iter_mut() {
            source.requested_bursts = 0;
        }
        sources.retain(|source| !ended.contains(&source.entity));
        instances.advance(delta, step.get("frame").as_u64().unwrap_or_default());
        let spawned = instances.frame_steps.iter().map(|step| {
            let batches = step.spawns.iter().map(|spawn| {
                Json::Array(vec![
                    spawn.render_key.into(),
                    spawn.count.into(),
                    spawn.seed.into(),
                    spawn.origin.x.into(),
                    spawn.axis.z.into(),
                ])
            });
            json_object! { "delta": step.delta_sec, "spawns": batches.collect::<Vec<_>>() }
        });
        let states = instances.by_entity.values().flat_map(|each| &each.states);
        steps.push(json_object! {
            "results": results, "sources": seen, "steps": spawned.collect::<Vec<_>>(),
            "since": states.map(|state| Json::from(state.since_spawn_sec)).collect::<Vec<_>>(),
            "longest": instances.longest_lifetime_sec(), "inspect": simulation.inspect(instances),
        });
    }
    steps.into()
}

fn run_command(command: &Json, files: &Rc<dyn Files>) -> Json {
    match command.str_or("op", "") {
        "net" => run_net(command, files),
        "play" => play(command, &**files),
        "schema" => sections::json_schema(),
        "parse" => Effect::parse(command.get("effect"), "effect")
            .map_or_else(fail, |effect| show_effect(&effect)),
        "keyed" => patch::to_keyed(command.get("effect")),
        "patch" => patch::patch(command.get("effect"), command.get("patch")).unwrap_or_else(fail),
        "revert" => patch::revert(
            command.get("before"),
            command.get("after"),
            command.get("now"),
        ),
        _ => "unknown command".into(),
    }
}

pub fn run(game: &str, commands: &str, out: &str) {
    let mut folders = FileSystem::default();
    folders.mount_folder("game", Path::new(game), 0, Access::ReadWrite);
    let files: Rc<dyn Files> = Rc::new(folders);
    let mut out = BufWriter::new(File::create(out).expect("the output can be written"));
    let lines = BufReader::new(File::open(commands).expect("the commands can be read")).lines();
    for line in lines {
        let line = line.expect("the line is text");
        let command = Json::parse(line.as_bytes()).expect("the line is JSON");
        let result = catch_unwind(AssertUnwindSafe(|| run_command(&command, &files)));
        let text = result.map_or("\"PANIC\"".into(), |json| json.to_compact_text());
        writeln!(out, "{text}").expect("the output can be written");
    }
}
