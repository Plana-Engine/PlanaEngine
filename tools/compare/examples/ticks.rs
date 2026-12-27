//! Loads the states that `cpp/ticks.cpp` wrote, runs each system of a tick once in the Rust engine and compares what it
//! left with what the C++ engine left:
//! `cargo run --release -p plana_compare --example ticks -- <game> <engine content> <game content> <recording.jsonl>...`

use std::collections::{BTreeMap, BTreeSet};
use std::path::PathBuf;
use std::process::ExitCode;
use std::sync::Arc;

use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use plana_ai::navigation::navigation_state::NavigationState;
use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Quat;
use plana_core::reflect::{FieldFilter, FieldValue, NamedEnum, Reflect};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game::Game;
use plana_gameplay::game_state::GameState;
use plana_gameplay::multiplayer::{Multiplayer, MultiplayerState};
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{SaveSlotItem, SaveSlots};
use plana_platform::file_system::{FileSystem, FileSystemConfig};
use plana_platform::input::InputFrame;
use plana_platform::input_actions::{InputActionMap, InputBindingsParams};
use plana_runtime::input_log::InputLog;
use plana_runtime::runtime::make_world;
use plana_world::audio_clock::AudioClock;
use plana_world::entity::EntityId;
use plana_world::player_settings::{GraphicsSettings, SoundSettings};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::World;
use plana_world::world_systems::ActiveCamera;
use third_person_sample::ThirdPersonSample;

/// What a world holds, by a path such as `component/Transform/<uuid>`.
type State = BTreeMap<String, Json>;

/// Systems that have another name in Rust.
const RENAMED: &[(&str, &str)] = &[
    ("gameplay.camera_rig", "gameplay.step_camera_rigs"),
    ("gameplay.follow_lag", "gameplay.step_follow_lags"),
    ("gameplay.ui_actions", "gameplay.relay_ui_actions"),
    ("gameplay.state_screens", "gameplay.change_state_screens"),
    ("gameplay.camera_shake", "gameplay.step_camera_shakes"),
    ("gameplay.kinematic_mover", "gameplay.step_kinematic_movers"),
    ("gameplay.state_transition", "gameplay.change_game_state"),
    ("gameplay.interaction", "gameplay.step_interactions"),
    (
        "gameplay.interaction_candidates",
        "gameplay.find_interaction_candidates",
    ),
    (
        "runtime.record_tick_start_poses",
        "runtime.record_tick_start_places",
    ),
    (
        "first_person_sample.spawn_player",
        "first_person_sample.spawn_players",
    ),
    (
        "third_person_sample.spawn_player",
        "third_person_sample.spawn_players",
    ),
    ("horror_sample.spawn_player", "horror_sample.spawn_players"),
    ("audio.update", "runtime.mix_sounds"),
    ("audio.sound_settings", "runtime.take_sound_settings"),
    ("audio.footsteps", "runtime.play_footsteps"),
    ("audio.play_sounds", "runtime.play_sounds"),
    ("audio.weather_sounds", "runtime.play_weather_sounds"),
    ("runtime.sequences", "runtime.play_sequences"),
    // It also hands poses to the ragdolls and places the feet, which needs the pose: `examples/pose.rs` compares that.
    (
        "gameplay.humanoid_post_physics",
        "gameplay.locomotion_input",
    ),
    ("navigation.build_navmesh", "ai.build_navmesh"),
    ("navigation.follow_paths", "ai.follow_paths"),
];
/// Counts that go on differently in the two engines.
const NOT_COMPARED: &[&str] = &["PlannedMeshVersion", NOT_IN_JSON];
/// Of `AnimatorRuntime`; Rust only keeps it in memory.
const NOT_IN_JSON: &str = "StateMovingClip";
const WHOLE_TICK: &str = "(whole tick)";
const DIFFERENCES_SHOWN: usize = 12;

/// The systems of physics move bodies by Rapier's rules, not by Jolt's.
const RAPIER: &str = "physics.";
/// The modules that ask physics.
const USE_BODIES: &[&str] = &[
    "ai.",
    "gameplay.step_camera_rigs",
    "gameplay.locomotion_input",
    "gameplay.find_interaction_candidates",
];

/// The sample games by the names that C++ gives them.
fn game_named(name: &str) -> Option<Box<dyn Game>> {
    match name {
        "first_person_sample" => Some(Box::new(FirstPersonSample)),
        "third_person_sample" => Some(Box::new(ThirdPersonSample)),
        "horror_sample" => Some(Box::new(HorrorSample)),
        _ => None,
    }
}

fn stage_named(name: &str) -> SystemStage {
    SystemStage::from_name(name).expect("a stage that both engines have")
}

/// The part of the state whose path begins with `kind`, by the rest of the path.
fn of_kind<'a>(state: &'a State, kind: &'a str) -> impl Iterator<Item = (&'a str, &'a Json)> {
    state
        .range(kind.to_owned()..)
        .map_while(move |(path, value)| Some((path.strip_prefix(kind)?, value)))
}

fn reflected<T: Reflect>(state: &State, name: &str) -> Option<T> {
    let mut value = T::default();
    value
        .patch(state.get(&format!("engine/{name}"))?, FieldFilter::All)
        .unwrap_or_else(|error| panic!("{name}: {}", error.message));
    Some(value)
}

fn read_fixed_time(values: &Json) -> FixedTime {
    let number = |name| values.get(name).as_f64().unwrap_or_default();
    let flag = |name| values.get(name).as_bool().unwrap_or_default();
    FixedTime {
        tick: values.get("Tick").as_u64().unwrap_or_default(),
        step_sec: number("StepSec"),
        delta_sec: number("DeltaSec") as f32,
        speed: number("Speed"),
        real_time: flag("RealTime"),
        deterministic: flag("Deterministic"),
        pause: match values.str_or("Pause", "None") {
            "ByGame" => TimePause::ByGame,
            "ByTools" => TimePause::ByTools,
            "SequencePreview" => TimePause::SequencePreview,
            _ => TimePause::None,
        },
        scene_started: flag("SceneStarted"),
    }
}

/// Spawns until the slot has the generation it had in C++; `keep` is false for a slot that nobody lives in.
fn fill_slot(world: &mut World, generation: u64, uuid: Uuid, name: &str) -> EntityId {
    loop {
        let entity = world
            .spawn_with_uuid(name, uuid)
            .expect("a UUID that is free");
        if u64::from(entity.generation) >= generation {
            return entity;
        }
        world.despawn(entity);
    }
}

fn load_entities(world: &mut World, state: &State) {
    let mut slots: BTreeMap<u64, (u64, Option<&str>)> = BTreeMap::new();
    for (uuid, slot) in of_kind(state, "entity/") {
        let number = |name| slot.get(name).as_u64().unwrap_or_default();
        slots.insert(number("Index"), (number("Generation"), Some(uuid)));
    }
    for (index, generation) in state["free_slots"].members() {
        let index = index.parse().expect("the number of a slot");
        slots.insert(index, (generation.as_u64().unwrap_or(1), None));
    }
    let mut free = Vec::new();
    for (generation, uuid) in slots.into_values() {
        if let Some(uuid) = uuid {
            let name = state.get(&format!("component/Name/{uuid}"));
            let name = name.map_or("", |name| name.str_or("Name", ""));
            let uuid = Uuid::parse(uuid).expect("the UUID of an entity");
            fill_slot(world, generation, uuid, name);
        } else {
            free.push(fill_slot(world, generation - 1, Uuid::new_random(), ""));
        }
    }
    for entity in free {
        world.despawn(entity);
    }
}

fn load_components(world: &mut World, state: &State, are_owned: bool, faults: &mut Vec<String>) {
    for (path, values) in of_kind(state, "component/") {
        let (name, uuid) = path.split_once('/').expect("a component and an entity");
        let pool = world.pool_by_name(name).filter(|_| name != "Name");
        if pool.is_none_or(|pool| pool.is_owned() != are_owned) {
            continue;
        }
        let uuid = Uuid::parse(uuid).expect("the UUID of an entity");
        let entity = world.entities().find_by_uuid(uuid).expect("an entity");
        let mut values = values.clone();
        values.members_mut().remove(NOT_IN_JSON);
        let mut one = Json::object();
        one.set(name, values);
        let read = if are_owned {
            world.restore_engine_state_json(entity, &one)
        } else {
            world.patch_components_json(entity, &one, FieldFilter::All)
        };
        if let Err(error) = read {
            faults.push(format!("{path}: {}", error.message));
        }
    }
}

/// Whatever Rust does not know yet is left out; what it refuses is returned.
fn load_state(world: &mut World, state: &State) -> Vec<String> {
    let mut faults = Vec::new();
    load_entities(world, state);
    // What a module adds beside another component is there before its own values are read.
    load_components(world, state, false, &mut faults);
    load_components(world, state, true, &mut faults);
    let mut check = |path: &str, result: Result<()>| {
        if let Err(error) = result {
            faults.push(format!("{path}: {}", error.message));
        }
    };
    for (name, values) in of_kind(state, "resource/") {
        if world.game_resource_type(name).is_some() {
            let mut one = Json::object();
            one.set(name, values.clone());
            match world.read_game_resources(&one, FieldFilter::All) {
                Ok(setters) => setters.into_iter().for_each(|set| set(world)),
                Err(error) => check(name, Err(error)),
            }
        }
    }
    for (name, values) in of_kind(state, "tuning/") {
        if world.find_tuning(name).is_some() {
            check(name, world.replace_tuning(name, values));
        }
    }
    let knows = |types: Vec<&'static plana_core::reflect::TypeInfo>| -> BTreeSet<&str> {
        types.iter().map(|info| info.name).collect()
    };
    let requests = knows(world.request_types());
    for (name, entries) in of_kind(state, "request/").filter(|(name, _)| requests.contains(name)) {
        for fields in entries.elements() {
            check(name, world.send_request_json(name, fields));
        }
    }
    let messages = knows(world.message_types());
    for (name, entries) in of_kind(state, "message/").filter(|(name, _)| messages.contains(name)) {
        for fields in entries.elements() {
            check(name, world.write_message_json(name, fields));
        }
    }
    load_engine_resources(world, state);
    world.set_seed(state["seed"].as_u64().unwrap_or_default());
    world.set_uuid_counter(state["uuid_counter"].as_u64().unwrap_or_default());
    faults
}

fn load_engine_resources(world: &mut World, state: &State) {
    if let Some(time) = state.get("engine/FixedTime") {
        world.set_resource(read_fixed_time(time));
    }
    if let Some(clock) = state.get("engine/AudioClock") {
        world.set_resource(AudioClock {
            frames: clock.get("Frames").as_u64().unwrap_or_default(),
            carried_fraction: clock.get("CarriedFraction").as_f64().unwrap_or_default(),
            ..AudioClock::default()
        });
    }
    if let Some(uuid) = state.get("engine/ActiveCamera").and_then(Json::as_str) {
        let entity = Uuid::parse(uuid).and_then(|uuid| world.entities().find_by_uuid(uuid));
        world.set_resource(ActiveCamera { entity });
    }
    if let Some(values) = state.get("engine/Multiplayer") {
        world.set_resource(Multiplayer {
            state: MultiplayerState::from_name(values.str_or("State", "")).unwrap_or_default(),
            end_reason: StringId::named(values.str_or("EndReason", "")),
        });
    }
    if let Some(slots) = state.get("engine/SaveSlots") {
        let read = |values: &Json| {
            let mut slot = SaveSlotItem::default();
            slot.patch(values, FieldFilter::All).expect("a save slot");
            slot
        };
        let slots = slots.elements().iter().map(read).collect();
        world.set_resource(SaveSlots { slots });
    }
    let known_names = InputActionMap::default()
        .resolve(
            world.tuning::<InputBindingsParams>(),
            0,
            StringId::default(),
            &InputFrame::default(),
            None,
        )
        .known_names;
    let mut inputs = PlayerInputs::default();
    for (slot, input) in inputs.slots.iter_mut().enumerate() {
        if let Some(log) = state.get(&format!("engine/PlayerInputs{slot}")) {
            let log = InputLog::from_json(log, 1.0).expect("the input of a tick");
            *input = log.tick(0).expect("one tick").actions.clone();
            input.known_names.clone_from(&known_names);
        }
    }
    world.set_resource(inputs);
    if let Some(value) = reflected::<GameState>(state, "GameState") {
        world.set_resource(value);
    }
    if let Some(value) = reflected::<SoundSettings>(state, "SoundSettings") {
        world.set_resource(value);
    }
    if let Some(value) = reflected::<GraphicsSettings>(state, "GraphicsSettings") {
        world.set_resource(value);
    }
}

fn read_state(world: &World) -> State {
    let mut state = State::new();
    state.insert("uuid_counter".into(), world.uuid_counter().into());
    for entity in world.entities().all() {
        let uuid = world.entities().uuid(entity).expect("a living entity");
        let mut slot = Json::object();
        slot.set("Index", entity.index);
        slot.set("Generation", entity.generation);
        state.insert(format!("entity/{uuid}"), slot);
        if !world.name_of(entity).is_empty() {
            let mut name = Json::object();
            name.set("Name", world.name_of(entity));
            state.insert(format!("component/Name/{uuid}"), name);
        }
        let whole = world.entity_to_json(entity, FieldFilter::All);
        for (name, values) in whole.get("Components").members() {
            state.insert(format!("component/{name}/{uuid}"), values.clone());
        }
    }
    for (name, values) in world.game_resources_to_json(FieldFilter::All).members() {
        state.insert(format!("resource/{name}"), values.clone());
    }
    for tuning in world.tunings() {
        let values = world.tuning_to_json(tuning.name, FieldFilter::All);
        state.insert(format!("tuning/{}", tuning.name), values);
    }
    for request in world.waiting_requests_to_json().elements() {
        let path = format!("request/{}", request.str_or("Request", ""));
        let entries = state.entry(path).or_insert_with(Json::array);
        entries.push(request.get("Fields").clone());
    }
    for info in world.message_types() {
        let entries = world.messages_to_json(info.name).unwrap_or(Json::Null);
        if !entries.elements().is_empty() {
            state.insert(format!("message/{}", info.name), entries);
        }
    }
    if let Some(camera) = world.resource::<ActiveCamera>() {
        let uuid = camera
            .entity
            .and_then(|entity| world.entities().uuid(entity));
        let uuid = uuid.unwrap_or_default().to_string();
        state.insert("engine/ActiveCamera".into(), uuid.into());
    }
    if let Some(game) = world.resource::<GameState>() {
        let values = Reflect::to_json(game, FieldFilter::All);
        state.insert("engine/GameState".into(), values);
    }
    if let Some(saves) = world.resource::<SaveSlots>() {
        let slots = saves.slots.iter();
        let slots: Vec<_> = slots
            .map(|slot| Reflect::to_json(slot, FieldFilter::All))
            .collect();
        state.insert("engine/SaveSlots".into(), Json::Array(slots));
    }
    state
}

/// Whether this world can hold what is at the path at all.
fn is_known(world: &World, path: &str) -> bool {
    let (kind, rest) = path.split_once('/').unwrap_or((path, ""));
    let name = rest.split('/').next().unwrap_or("");
    let has = |types: Vec<&'static plana_core::reflect::TypeInfo>| {
        types.iter().any(|info| info.name == name)
    };
    match kind {
        "component" => world.pool_by_name(name).is_some(),
        "resource" => world.game_resource_type(name).is_some(),
        "tuning" => world.find_tuning(name).is_some(),
        "request" => has(world.request_types()),
        "message" => has(world.message_types()),
        "engine" => ["ActiveCamera", "GameState", "SaveSlots"].contains(&name),
        "entity" | "uuid_counter" => true,
        _ => false,
    }
}

/// 1 mm, 0.1 degrees, 0.0001 of the number.
fn tolerance_of(field: &str, larger: f64) -> f64 {
    let is_length = ["Position", "Offset", "Point", "Destination", "Corners", "M"]
        .iter()
        .any(|ending| field.ends_with(ending));
    let own: f64 = if is_length {
        0.001
    } else if field.ends_with("Deg") {
        0.1
    } else if field.ends_with("Rad") {
        0.001_75
    } else {
        0.000_01
    };
    own.max(larger * 0.000_1)
}

fn read_rotation(value: &Json) -> Option<Quat> {
    FieldValue::from_json(value, FieldFilter::All).ok()
}

fn angle_between_deg(one: Quat, other: Quat) -> f32 {
    let turn = one.inverse() * other;
    let sine = turn.x.hypot(turn.y).hypot(turn.z);
    2.0 * sine.atan2(turn.w.abs()).to_degrees()
}

/// Adds each value that differs, with where it is.
fn compare(path: &str, field: &str, cpp: &Json, rust: &Json, out: &mut Vec<String>) {
    if NOT_COMPARED.contains(&field) {
        return;
    }
    let differs = match (cpp, rust) {
        (Json::Object(_), Json::Object(_)) => {
            let names: BTreeSet<_> = cpp.members().keys().chain(rust.members().keys()).collect();
            for name in names {
                let inner = format!("{path}.{name}");
                compare(&inner, name, cpp.get(name), rust.get(name), out);
            }
            false
        }
        (Json::Array(left), Json::Array(right)) if left.len() == right.len() => {
            // Looking straight up, one rotation has many angles.
            let rotations = (read_rotation(cpp), read_rotation(rust));
            if let (true, (Some(one), Some(other))) = (field.ends_with("Rotation"), rotations) {
                angle_between_deg(one, other) > 0.1
            } else {
                for (index, (one, other)) in std::iter::zip(left, right).enumerate() {
                    compare(&format!("{path}[{index}]"), field, one, other, out);
                }
                false
            }
        }
        _ => match (cpp.as_f64(), rust.as_f64()) {
            (Some(one), Some(other)) => {
                (one - other).abs() > tolerance_of(field, one.abs().max(other.abs()))
            }
            _ => cpp != rust,
        },
    };
    if differs {
        out.push(format!(
            "{path}: C++ {}, Rust {}",
            cpp.to_compact_text(),
            rust.to_compact_text()
        ));
    }
}

/// What came of all runs of one system.
#[derive(Default)]
struct Outcome {
    runs: usize,
    /// Runs in which C++ changed something that Rust knows.
    changing_runs: usize,
    differing_runs: usize,
    differences: Vec<String>,
}

/// The state with the values that are new or different; null takes one out.
fn apply_changes(state: &mut State, changes: &Json) {
    for (path, value) in changes.members() {
        if value.is_null() {
            state.remove(path);
        } else {
            state.insert(path.clone(), value.clone());
        }
    }
}

fn system_names(systems: &Scheduler) -> impl Iterator<Item = String> {
    systems
        .timings()
        .map(|(system, _)| system.name().to_owned())
}

fn enable_only(systems: &mut Scheduler, wanted: Option<&str>) {
    for name in system_names(systems).collect::<Vec<_>>() {
        systems.set_enabled(&name, wanted.is_none_or(|wanted| wanted == name));
    }
}

fn run_physics_system(world: &mut World, systems: &mut Scheduler, name: &str) {
    enable_only(systems, Some(name));
    systems
        .run_stage(SystemStage::Physics, world)
        .expect("a schedule that builds");
}

fn cpp_mesh_version(state: &State) -> Option<u64> {
    state.get("engine/Navigation")?.get("MeshVersion").as_u64()
}

fn version_of_mesh(world: &World) -> u64 {
    world
        .resource::<NavigationState>()
        .map_or(0, NavigationState::mesh_version)
}

/// Which mesh a path was planned on is a count of its own in each engine: planned on the current one stays so.
fn mark_planned_paths(world: &mut World, state: &State, version: u64) {
    let cpp_version = cpp_mesh_version(state);
    for (uuid, runtime) in of_kind(state, "component/NavigationAgentRuntime/") {
        let planned = runtime.get("PlannedMeshVersion").as_u64();
        let is_current = planned.is_some() && planned == cpp_version;
        let mut values = Json::object();
        values.set(
            "PlannedMeshVersion",
            if is_current {
                version.into()
            } else {
                Json::Null
            },
        );
        let mut one = Json::object();
        one.set("NavigationAgentRuntime", values);
        let uuid = Uuid::parse(uuid).expect("the UUID of an entity");
        let entity = world.entities().find_by_uuid(uuid).expect("an entity");
        world
            .restore_engine_state_json(entity, &one)
            .expect("a version of the mesh");
    }
}

fn uses_navigation(system: &str) -> bool {
    matches!(system, "ai.build_navmesh" | "ai.follow_paths" | WHOLE_TICK)
}

/// The waits between sounds come from random numbers that are not recorded; only their countdown can be compared.
fn is_new_random_wait(path: &str, before: &State, after: &State) -> bool {
    let wait_sec = |state: &State| state.get(path)?.get("WaitSec").as_f64();
    path.starts_with("component/AmbientSoundRuntime/") && wait_sec(after) > wait_sec(before)
}

type Outcomes = BTreeMap<String, Outcome>;

struct Comparison {
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
    game: Option<Box<dyn Game>>,
    ported: BTreeSet<String>,
    /// Goes on from tick to tick, because a mesh arrives the tick after its obstacles moved. `None` after a gap.
    navigation: Option<NavigationState>,
    outcomes: Outcomes,
}

impl Comparison {
    fn outcome(&mut self, name: &str) -> &mut Outcome {
        self.outcomes.entry(name.to_owned()).or_default()
    }

    /// Returns the version of the mesh.
    fn load_navigation(&self, world: &mut World, systems: &mut Scheduler, state: &State) -> u64 {
        match &self.navigation {
            Some(navigation) => world.set_resource(navigation.clone()),
            None if state["engine/Navigation"].get("IsBuilt").as_bool() == Some(false) => {}
            None => {
                run_physics_system(world, systems, "ai.build_navmesh");
                // The system took the waiting requests, which belong to the run that is compared.
                let name = "NavigationRebuildRequest";
                let waiting = state.get(&format!("request/{name}"));
                for fields in waiting.map_or(&[][..], Json::elements) {
                    world
                        .send_request_json(name, fields)
                        .expect("a request that was read before");
                }
            }
        }
        let version = version_of_mesh(world);
        mark_planned_paths(world, state, version);
        version
    }

    fn make_engine(&self) -> (World, Scheduler) {
        make_world(1, &self.files, &self.assets, self.game.as_deref())
            .expect("an engine that starts")
    }

    /// `system` is `None` for a whole tick.
    fn run(&mut self, tick: u64, system: Option<(&str, SystemStage)>, before: &State, cpp: &State) {
        let (mut world, mut systems) = self.make_engine();
        let name = system.map_or(WHOLE_TICK, |(name, _)| name);
        let mut faults = load_state(&mut world, before);
        if system.is_none() || USE_BODIES.iter().any(|module| name.starts_with(module)) {
            // Neither the bodies nor the mesh are in the state, but they follow from it.
            run_physics_system(&mut world, &mut systems, "physics.sync_from_world");
            load_components(&mut world, before, true, &mut faults);
        }
        let mesh_version =
            uses_navigation(name).then(|| self.load_navigation(&mut world, &mut systems, before));
        let loaded = read_state(&world);
        let mut differences = faults;
        for (path, value) in before.iter().filter(|(path, _)| is_known(&world, path)) {
            let rust = loaded.get(path).unwrap_or(&Json::Null);
            compare(path, "", value, rust, &mut differences);
        }
        let loading = self.outcome("(loading the state)");
        loading.runs += 1;
        loading.differing_runs += usize::from(!differences.is_empty());
        loading.differences.append(&mut differences);

        enable_only(&mut systems, system.map(|_| name));
        for stage in SystemStage::ALL.iter().map(|&(_, stage)| stage) {
            let runs = match system {
                Some((_, wanted)) => stage == wanted,
                None => stage < SystemStage::FrameUpdate,
            };
            if runs {
                systems
                    .run_stage(stage, &mut world)
                    .expect("a schedule that builds");
            }
        }
        let rust = read_state(&world);
        let paths: BTreeSet<_> = [before, cpp, &loaded, &rust]
            .iter()
            .flat_map(|state| state.keys())
            .filter(|path| is_known(&world, path))
            .collect();
        let mut has_changed = false;
        for path in paths {
            let was_changed = before.get(path) != cpp.get(path);
            has_changed |= was_changed;
            if is_new_random_wait(path, before, cpp) {
                continue;
            }
            if !was_changed && loaded.get(path) == rust.get(path) {
                continue;
            }
            let [cpp, rust] = [cpp, &rust].map(|state| state.get(path).unwrap_or(&Json::Null));
            compare(path, "", cpp, rust, &mut differences);
        }
        if let Some(loaded_version) = mesh_version {
            let [old, new] = [before, cpp].map(cpp_mesh_version);
            if (old != new) != (version_of_mesh(&world) != loaded_version) {
                differences.push(format!("a new mesh arrived: C++ {}", old != new));
            }
            self.navigation = world.resource().cloned();
        }
        let outcome = self.outcome(name);
        outcome.runs += 1;
        outcome.changing_runs += usize::from(has_changed);
        outcome.differing_runs += usize::from(!differences.is_empty());
        let differences = differences.into_iter();
        outcome
            .differences
            .extend(differences.map(|text| format!("tick {tick}: {text}")));
    }

    fn new(game: &str, files: &Arc<FileSystem>, assets: &Arc<AssetManager>) -> Self {
        let mut comparison = Self {
            files: files.clone(),
            assets: assets.clone(),
            game: game_named(game),
            ported: BTreeSet::new(),
            navigation: None,
            outcomes: BTreeMap::new(),
        };
        let (_, systems) = comparison.make_engine();
        let ported = system_names(&systems).filter(|name| !name.starts_with(RAPIER));
        comparison.ported = ported.collect();
        comparison
    }

    fn add(&mut self, outcomes: Outcomes) {
        for (name, outcome) in outcomes {
            let sum = self.outcome(&name);
            sum.runs += outcome.runs;
            sum.changing_runs += outcome.changing_runs;
            sum.differing_runs += outcome.differing_runs;
            sum.differences.extend(outcome.differences);
        }
    }

    /// `lines` begin with the state of a tick.
    fn read_ticks<'a>(&mut self, lines: impl Iterator<Item = &'a &'a str>) {
        let mut tick = 0;
        let mut state = State::new();
        for line in lines {
            let line = Json::parse(line.as_bytes()).expect("JSON");
            if let Some(whole) = line.find("State") {
                let next = line.get("Tick").as_u64().unwrap_or_default();
                if next != tick + 1 {
                    self.navigation = None;
                }
                tick = next;
                state = whole.members().clone();
                continue;
            }
            let system = line.find("System").and_then(Json::as_str);
            let system = system.map(|name| {
                let renamed = RENAMED.iter().find(|(cpp, _)| *cpp == name);
                let name = renamed.map_or(name, |(_, rust)| rust);
                (name, stage_named(line.str_or("Stage", "")))
            });
            if let Some((name, _)) = system.filter(|(name, _)| !self.ported.contains(*name)) {
                self.outcome(&format!("{name} (not ported)")).runs += 1;
                apply_changes(&mut state, line.get("Changes"));
                continue;
            }
            let mut after = state.clone();
            apply_changes(&mut after, line.get("Changes"));
            self.run(tick, system, &state, &after);
            state = after;
        }
    }

    fn report(&self) -> bool {
        let mut is_equal = true;
        for (name, outcome) in &self.outcomes {
            println!(
                "{name}: {} runs, {} with changes, {} differ",
                outcome.runs, outcome.changing_runs, outcome.differing_runs
            );
            for difference in outcome.differences.iter().take(DIFFERENCES_SHOWN) {
                println!("    {difference}");
            }
            is_equal &= outcome.differences.is_empty();
        }
        is_equal
    }
}

/// Splits a recording between the processors, at the start of a tick.
fn compare_in_parts(
    recording: &str,
    make_comparison: impl Fn() -> Comparison + Sync,
) -> Vec<Outcomes> {
    let lines: Vec<_> = recording.lines().collect();
    let ticks: Vec<_> = lines
        .chunk_by(|_, next| !next.starts_with("{\"State\""))
        .collect();
    let parts = std::thread::available_parallelism().map_or(1, usize::from);
    std::thread::scope(|scope| {
        let workers: Vec<_> = ticks
            .chunks(ticks.len().div_ceil(parts).max(1))
            .map(|ticks| {
                scope.spawn(|| {
                    let mut comparison = make_comparison();
                    comparison.read_ticks(ticks.iter().copied().flatten());
                    comparison.outcomes
                })
            })
            .collect();
        let results = workers.into_iter().map(std::thread::ScopedJoinHandle::join);
        results
            .map(|result| result.expect("a part that ran to its end"))
            .collect()
    })
}

fn main() -> ExitCode {
    let arguments: Vec<_> = std::env::args().skip(1).collect();
    let [game, content, game_content, recordings @ ..] = &arguments[..] else {
        eprintln!("usage: ticks <game> <engine content> <game content> <recording.jsonl>...");
        return ExitCode::FAILURE;
    };
    let files = Arc::new(FileSystem::open(&FileSystemConfig {
        content_root: Some(PathBuf::from(content)),
        game_content_root: Some(PathBuf::from(game_content)),
        ..FileSystemConfig::default()
    }));
    let assets = Arc::new(AssetManager::new(files.clone()));
    let mut comparison = Comparison::new(game, &files, &assets);
    for recording in recordings {
        let text = std::fs::read_to_string(recording)
            .unwrap_or_else(|error| panic!("{recording}: {error}"));
        for part in compare_in_parts(&text, || Comparison::new(game, &files, &assets)) {
            comparison.add(part);
        }
    }
    if comparison.report() {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
