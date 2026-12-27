//! Save slots, and the file that holds a saved game or the game across a restart of the engine.

use std::collections::BTreeSet;

use plana_core::asset_path::{Scene, ScenePath, check_form};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::names::is_file_name_character;
use plana_core::person_id::PersonId;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::{FieldFilter, TypeInfo};
use plana_core::schema_upgrade::{
    SchemaUpgradeStep, current_schema_version, upgrade_schema_version,
};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_core::{bail, json_object};
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey};
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::query::With;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::{MessageWriter, ResMut, Taker};
use plana_world::world::resources::ResourceSetter;
use plana_world::world::{Message, Request, World};
use plana_world::{Component, NamedEnum, Reflect, Resource};

use crate::game_state::GameState;
use crate::player::{MAX_PLAYER_SLOTS, Player};

/// Writes the game into a save slot once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct SaveGameRequest {
    /// Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json
    pub slot: StringId,
}
impl Request for SaveGameRequest {}

/// Loads a save slot once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct LoadGameRequest {
    /// Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json
    pub slot: StringId,
}
impl Request for LoadGameRequest {}

/// Deletes a save slot once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct DeleteSaveRequest {
    /// Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json
    pub slot: StringId,
}
impl Request for DeleteSaveRequest {}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum SaveSlotOperation {
    #[default]
    Save,
    Load,
    Delete,
}

/// A save slot was saved, loaded or deleted, or could not be
///
/// It is readable on the tick after the request. After a load that is the loaded scene's first tick, so an `on_enter`
/// system can tell a loaded game from a new one.
#[derive(Clone, Debug, Reflect)]
pub struct SaveSlotResultMessage {
    /// The slot the request named
    pub slot: StringId,
    /// What the request asked for
    pub operation: SaveSlotOperation,
    /// Why it failed; empty when it worked
    pub error: String,
}
impl Message for SaveSlotResultMessage {}

impl SaveSlotResultMessage {
    pub fn succeeded(&self) -> bool {
        self.error.is_empty()
    }
}

/// A save file the player has
#[derive(Clone, Debug, Reflect)]
pub struct SaveSlotItem {
    /// Save slot name
    pub slot: StringId,
    /// When the file was written: seconds since 1970-01-01 UTC
    pub written_unix_sec: i64,
}

/// The save files the player has, in order of their names; the engine keeps it up to date.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = GameplayKey)]
pub struct SaveSlots {
    pub slots: Vec<SaveSlotItem>,
}

impl SaveSlots {
    pub fn find(&self, slot: StringId) -> Option<&SaveSlotItem> {
        self.slots.iter().find(|item| item.slot == slot)
    }
}

/// Sent by the runtime alone: the save files there are now, and how a save, load or delete went
///
/// It is a request, so a replay repeats the recorded answer instead of reading or writing the player's files.
#[derive(Clone, Debug, Reflect)]
pub struct SaveSlotsUpdateRequest {
    /// Every save file
    pub slots: Vec<SaveSlotItem>,
    /// The slot a request named; empty when only the list changed
    pub answered_slot: StringId,
    /// What that request asked for
    pub operation: SaveSlotOperation,
    /// Why it failed; empty when it worked
    pub error: String,
}
impl Request for SaveSlotsUpdateRequest {}

/// Save files keep this entity and its children
#[derive(Clone, Debug, Reflect, Component)]
pub struct Saved {}

pub fn register_save_game_types(world: &mut World) {
    world.register::<Saved>();
    world.register_request::<SaveGameRequest>();
    world.register_request::<LoadGameRequest>();
    world.register_request::<DeleteSaveRequest>();
    world.register_request::<SaveSlotsUpdateRequest>();
    world.register_message::<SaveSlotResultMessage>();
    world.set_resource(SaveSlots::default());
}

fn update_save_slots(
    mut updates: Taker<SaveSlotsUpdateRequest>,
    mut known: ResMut<SaveSlots>,
    mut results: MessageWriter<SaveSlotResultMessage>,
) {
    for update in updates.take() {
        known.slots = update.slots;
        if !update.answered_slot.is_empty() {
            results.write(SaveSlotResultMessage {
                slot: update.answered_slot,
                operation: update.operation,
                error: update.error,
            });
        }
    }
}

pub fn add_save_game_systems(systems: &mut Scheduler) {
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::Input, update_save_slots)
        .in_pause(WhilePaused::RunsInGamePause);
}

const SLOT_FILE_SUFFIX: &str = ".save.json";
const MAX_SLOT_NAME_LENGTH: usize = 64;

pub fn save_slot_path(slot: StringId) -> Result<String> {
    let name = slot.text();
    if name.is_empty()
        || name.len() > MAX_SLOT_NAME_LENGTH
        || !name.chars().all(is_file_name_character)
    {
        bail!("save slot '{name}': expected 1 to {MAX_SLOT_NAME_LENGTH} of a-z, 0-9, '_' and '-'");
    }
    Ok(format!("save://{name}{SLOT_FILE_SUFFIX}"))
}

/// `None` for a file that is no save slot.
pub fn slot_of_save_file(path: &str) -> Option<StringId> {
    let name = path.strip_suffix(SLOT_FILE_SUFFIX)?;
    let slot = StringId::new(name.rsplit('/').next().unwrap_or(name));
    save_slot_path(slot).is_ok().then_some(slot)
}

const UPGRADE_STEPS: &[SchemaUpgradeStep] = &[];

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum SaveScope {
    #[default]
    Game,
    /// Everything, for the same game to go on in a new engine process.
    FastRestart,
}

impl SaveScope {
    fn filter(self) -> FieldFilter {
        match self {
            Self::Game => FieldFilter::Saved,
            Self::FastRestart => FieldFilter::All,
        }
    }

    /// Whether the save holds this engine state, which is put back apart from the rest.
    fn keeps_engine_state(self, pool: &dyn AnyPool) -> bool {
        pool.is_owned() && (self == Self::FastRestart || pool.info().saved_in_game)
    }

    /// A Fast Restart also carries a new scene that has no file yet.
    fn check_scene(self, scene: &str) -> Result<()> {
        if self == Self::FastRestart && scene.is_empty() {
            return Ok(());
        }
        check_form::<Scene>(scene)
    }
}

#[derive(Clone, Debug)]
pub struct FastRestartRun {
    pub tick: u64,
    pub random_seed: u64,
    pub paused: bool,
    pub played: bool,
    /// Of a scene that has no file yet.
    pub new_scene_name: String,
    pub scene_edits: Json,
    pub play_start_scene: String,
    pub play_start_tick: u64,
    pub play_start_scene_edits: Json,
    /// Changed fields by tuning.
    pub unsaved_tuning: Json,
    /// File path to the effect as edited.
    pub unsaved_particle_effects: Json,
    /// Material path to its fields as edited.
    pub unsaved_materials: Json,
}

impl Default for FastRestartRun {
    fn default() -> Self {
        Self {
            tick: 0,
            random_seed: 0,
            paused: false,
            played: false,
            new_scene_name: String::new(),
            scene_edits: Json::object(),
            play_start_scene: String::new(),
            play_start_tick: 0,
            play_start_scene_edits: Json::object(),
            unsaved_tuning: Json::object(),
            unsaved_particle_effects: Json::object(),
            unsaved_materials: Json::object(),
        }
    }
}

impl FastRestartRun {
    fn write(&self, root: &mut Json) {
        root.set("Tick", self.tick);
        root.set("RandomSeed", self.random_seed);
        root.set("Paused", self.paused);
        root.set("Played", self.played);
        root.set("NewSceneName", self.new_scene_name.clone());
        root.set("SceneEdits", self.scene_edits.clone());
        root.set("PlayStartScene", self.play_start_scene.clone());
        root.set("PlayStartTick", self.play_start_tick);
        root.set("PlayStartSceneEdits", self.play_start_scene_edits.clone());
        root.set("UnsavedTuning", self.unsaved_tuning.clone());
        root.set(
            "UnsavedParticleEffects",
            self.unsaved_particle_effects.clone(),
        );
        root.set("UnsavedMaterials", self.unsaved_materials.clone());
    }

    fn read(reader: &mut JsonObjectReader) -> Self {
        let mut run = Self::default();
        reader.read("Tick", &mut run.tick);
        reader.read("RandomSeed", &mut run.random_seed);
        reader.read("Paused", &mut run.paused);
        reader.read("Played", &mut run.played);
        reader.read("NewSceneName", &mut run.new_scene_name);
        reader.read("PlayStartScene", &mut run.play_start_scene);
        reader.read("PlayStartTick", &mut run.play_start_tick);
        for (key, value) in [
            ("SceneEdits", &mut run.scene_edits),
            ("PlayStartSceneEdits", &mut run.play_start_scene_edits),
            ("UnsavedTuning", &mut run.unsaved_tuning),
            ("UnsavedParticleEffects", &mut run.unsaved_particle_effects),
            ("UnsavedMaterials", &mut run.unsaved_materials),
        ] {
            if let Some(found) = reader.find(key) {
                value.clone_from(found);
            }
        }
        run
    }
}

#[derive(Clone, Debug)]
pub struct SavedEntity {
    pub uuid: Uuid,
    pub name: String,
    pub components: Json,
    pub engine_state: Json,
    pub spawned_at_runtime: bool,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SavedPlayer {
    /// Files of older versions name only the slot.
    pub person: Option<PersonId>,
    pub slot: Option<u32>,
    pub controlled: Uuid,
}

#[derive(Default)]
pub struct SaveContents {
    pub scope: SaveScope,
    pub scene: ScenePath,
    pub game_state: StringId,
    /// Only a Fast Restart comes back paused.
    pub game_pause: StringId,
    pub game_resources: Vec<ResourceSetter>,
    pub entities: Vec<SavedEntity>,
    pub players: Vec<SavedPlayer>,
    pub uuid_counter: u64,
    pub run: FastRestartRun,
    /// What this build does not know of a Fast Restart from another build.
    pub dropped: Vec<String>,
}

// Writing

pub fn save_game_to_json(world: &World, scene: &str) -> Result<Json> {
    write_save(world, scene, SaveScope::Game)
}

pub fn fast_restart_to_json(world: &World, scene: &str, run: &FastRestartRun) -> Result<Json> {
    let mut root = write_save(world, scene, SaveScope::FastRestart)?;
    root.set("Scope", SaveScope::FastRestart.name());
    run.write(&mut root);
    Ok(root)
}

fn saved_entities(world: &World, scope: SaveScope) -> Vec<EntityId> {
    let mut entities = match scope {
        SaveScope::Game => {
            let marked: Vec<_> = world
                .query_filtered::<EntityId, With<Saved>>()
                .iter()
                .collect();
            world.with_descendants(&marked)
        }
        SaveScope::FastRestart => world.entities().all(),
    };
    entities.sort_by_key(|&entity| world.entities().uuid(entity));
    entities
}

fn write_save(world: &World, scene: &str, scope: SaveScope) -> Result<Json> {
    scope
        .check_scene(scene)
        .context(format!("save: scene '{scene}'"))?;
    let filter = scope.filter();
    let mut root = json_object! {
        "SchemaVersion": current_schema_version(UPGRADE_STEPS),
        "Scene": scene,
        "GameResources": world.game_resources_to_json(filter),
    };
    if let Some(state) = world.resource::<GameState>()
        && !state.current.is_empty()
    {
        root.set("GameState", state.current.text());
        if scope == SaveScope::FastRestart && state.is_paused() {
            root.set("GamePause", state.pause.text());
        }
    }
    let saved = saved_entities(world, scope);
    let entities: Vec<_> = saved
        .iter()
        .map(|&entity| entity_to_json(world, entity, filter))
        .collect();
    let players: Vec<_> = world
        .query::<&Player>()
        .iter()
        .filter_map(|player| {
            let controlled = world.entities().resolve(&player.controlled)?;
            saved.contains(&controlled).then(|| player_to_json(player))
        })
        .collect();
    if !entities.is_empty() {
        root.set("Entities", entities);
        root.set("UuidCounter", world.uuid_counter());
    }
    if !players.is_empty() {
        root.set("Players", players);
    }
    Ok(root)
}

fn entity_to_json(world: &World, entity: EntityId, filter: FieldFilter) -> Json {
    let mut entry = world.entity_to_json(entity, filter);
    for pool in world.pools_of(entity) {
        if pool.info().saved_in_game
            && let Some(values) = pool.read_json(entity, FieldFilter::All)
        {
            entry
                .entry_object("Components")
                .set(pool.info().name, values);
        }
    }
    if world.is_spawned_at_runtime(entity) {
        entry.set("SpawnedAtRuntime", true);
    }
    entry
}

fn player_to_json(player: &Player) -> Json {
    let mut entry = json_object! { "Controlled": player.controlled.id.to_string() };
    if player.person.is_valid() {
        entry.set("Person", player.person.to_string());
    }
    if let Some(slot) = player.slot {
        entry.set("Slot", slot);
    }
    entry
}

// Reading

/// Reads a save for `world`, which it only looks at: the caller puts the contents into it.
pub fn save_game_from_json(root: Json, world: &World, scope: SaveScope) -> Result<SaveContents> {
    save_game_from_json_with(root, world, scope, UPGRADE_STEPS)
}

pub fn save_game_from_json_with(
    mut root: Json,
    world: &World,
    scope: SaveScope,
    upgrade_steps: &[SchemaUpgradeStep],
) -> Result<SaveContents> {
    upgrade_schema_version(&mut root, upgrade_steps).context("save")?;
    let is_fast_restart = root.str_or("Scope", "") == SaveScope::FastRestart.name();
    if is_fast_restart != (scope == SaveScope::FastRestart) {
        bail!("save.Scope: expected a {} file", scope.name());
    }
    let mut contents = SaveContents {
        scope,
        ..SaveContents::default()
    };
    if scope == SaveScope::FastRestart {
        contents.dropped = Dropper::drop_unknown(&mut root, world);
    }

    let (mut scene, mut state, mut pause) = (String::new(), String::new(), String::new());
    let mut reader = JsonObjectReader::new(&root, "save");
    reader.skip("SchemaVersion");
    reader.read_required("Scene", &mut scene);
    reader.read("GameState", &mut state);
    reader.read("UuidCounter", &mut contents.uuid_counter);
    let resources = reader.find("GameResources");
    let entities = reader.find("Entities");
    let players = reader.find("Players");
    if scope == SaveScope::FastRestart {
        reader.skip("Scope");
        reader.read("GamePause", &mut pause);
        contents.run = FastRestartRun::read(&mut reader);
    }
    reader.finish()?;
    if [entities, players]
        .iter()
        .flatten()
        .any(|list| !list.is_array())
    {
        bail!("save.Entities and save.Players: expected arrays");
    }
    scope
        .check_scene(&scene)
        .context(format!("save.Scene '{scene}'"))?;
    contents.scene = ScenePath::from_text(scene);
    contents.game_pause = StringId::new(&pause);
    contents.game_state = StringId::new(&state);
    if !state.is_empty() && !has_state(world, contents.game_state) {
        bail!("save.GameState: '{state}' is not a state of this game");
    }
    contents.game_resources = world
        .read_game_resources(resources.unwrap_or(&Json::object()), scope.filter())
        .context("save")?;
    if let Some(entities) = entities {
        contents.entities = read_entities(entities, world, scope)?;
    }
    if let Some(players) = players {
        contents.players = read_players(players, &contents.entities)?;
    }
    Ok(contents)
}

fn has_state(world: &World, state: StringId) -> bool {
    world
        .resource::<GameState>()
        .is_some_and(|states| states.has(state))
}

fn read_uuid(path: &str, text: &str) -> Result<Uuid> {
    Uuid::parse(text)
        .filter(|uuid| uuid.is_valid())
        .ok_or_else(|| Error::invalid(format!("{path}: '{text}' is not a Uuid")))
}

fn read_entities(entities: &Json, world: &World, scope: SaveScope) -> Result<Vec<SavedEntity>> {
    let mut staging = World::new(world.entities().seed());
    world.register_components_in(&mut staging);
    staging.prefabs = world.prefabs.clone();
    let mut saved = Vec::new();
    for (index, json) in entities.elements().iter().enumerate() {
        let path = format!("save.Entities[{index}]");
        let entity = read_entity(json, &path, world, scope)?;
        let Some(staged) = staging.spawn_with_uuid(&entity.name, entity.uuid) else {
            bail!("{path}: Uuid {} is saved twice", entity.uuid);
        };
        staging
            .patch_components_json(staged, &entity.components, scope.filter())
            .map_err(|error| Error::invalid(format!("{path}: {error}")))?;
        saved.push(entity);
    }
    let errors = staging.find_all_rule_errors();
    if !errors.is_empty() {
        bail!("save.Entities break component rules:\n{errors}");
    }
    Ok(saved)
}

fn read_entity(json: &Json, path: &str, world: &World, scope: SaveScope) -> Result<SavedEntity> {
    let mut entity = SavedEntity {
        uuid: Uuid::default(),
        name: String::new(),
        components: Json::object(),
        engine_state: Json::object(),
        spawned_at_runtime: false,
    };
    let mut uuid = String::new();
    let mut reader = JsonObjectReader::new(json, path);
    reader.read_required("Uuid", &mut uuid);
    reader.read("Name", &mut entity.name);
    reader.read("SpawnedAtRuntime", &mut entity.spawned_at_runtime);
    let components = reader.find("Components");
    reader.finish()?;
    entity.uuid = read_uuid(&format!("{path}.uuid"), &uuid)?;
    match components {
        Some(components) if components.is_object() => {
            for (name, fields) in components.members() {
                let pool = world
                    .pool_by_name(name)
                    .filter(|&pool| scope.keeps_engine_state(pool));
                if let Some(pool) = pool {
                    pool.patched(EntityId::default(), fields, FieldFilter::All)
                        .context(path)?;
                    entity.engine_state.set(name, fields.clone());
                } else {
                    entity.components.set(name, fields.clone());
                }
            }
        }
        Some(other) => entity.components = other.clone(),
        None => {}
    }
    Ok(entity)
}

fn read_players(players: &Json, entities: &[SavedEntity]) -> Result<Vec<SavedPlayer>> {
    let mut saved: Vec<SavedPlayer> = Vec::new();
    for (index, json) in players.elements().iter().enumerate() {
        let path = format!("save.Players[{index}]");
        let (mut person, mut controlled) = (String::new(), String::new());
        let mut reader = JsonObjectReader::new(json, path.as_str());
        reader.read("Person", &mut person);
        let slot = reader.read_optional("Slot");
        reader.read_required("Controlled", &mut controlled);
        reader.finish()?;
        if person.is_empty() && slot.is_none() {
            bail!("{path}: needs a person or a slot");
        }
        if let Some(slot) = slot
            && (slot as usize >= MAX_PLAYER_SLOTS
                || saved.iter().any(|other| other.slot == Some(slot)))
        {
            bail!("{path}.Slot: {slot} is not a free slot below {MAX_PLAYER_SLOTS}");
        }
        let person = if person.is_empty() {
            None
        } else {
            let Some(parsed) = PersonId::parse(&person) else {
                bail!("{path}.person: '{person}' is not a person's Uuid");
            };
            if saved.iter().any(|other| other.person == Some(parsed)) {
                bail!("{path}.person: {person} is saved twice");
            }
            Some(parsed)
        };
        let uuid = read_uuid(&format!("{path}.controlled"), &controlled)?;
        if entities.iter().all(|entity| entity.uuid != uuid) {
            bail!("{path}.Controlled: {controlled} is not a saved entity");
        }
        saved.push(SavedPlayer {
            person,
            slot,
            controlled: uuid,
        });
    }
    Ok(saved)
}

/// Takes out of a Fast Restart file what the changed game no longer knows, and says what that was.
///
/// What is not an object stays as it is; reading the save then says so.
#[derive(Default)]
struct Dropper {
    dropped: BTreeSet<String>,
}

impl Dropper {
    fn drop_unknown(root: &mut Json, world: &World) -> Vec<String> {
        let mut dropper = Self::default();
        dropper.drop_game_state(root, world);
        if let Some(resources) = root.find_mut("GameResources")
            && resources.is_object()
        {
            dropper.drop_from_members(
                resources,
                "game resource",
                |name| world.game_resource_type(name),
                |name, fields| {
                    let read = world.read_game_resources(&only(name, fields), FieldFilter::All);
                    read.map(|_| ())
                },
            );
        }
        if let Some(Json::Array(entities)) = root.find_mut("Entities") {
            for components in entities
                .iter_mut()
                .filter_map(|entity| entity.find_mut("Components"))
                .filter(|components| components.is_object())
            {
                dropper.drop_from_members(
                    components,
                    "component",
                    |name| world.pool_by_name(name).map(AnyPool::info),
                    |name, fields| {
                        let pool = world
                            .pool_by_name(name)
                            .ok_or_else(|| Error::new(ErrorCode::NotFound, name))?;
                        pool.patched(EntityId::default(), fields, FieldFilter::All)
                            .map(|_| ())
                    },
                );
            }
        }
        dropper.dropped.into_iter().collect()
    }

    fn drop_game_state(&mut self, root: &mut Json, world: &World) {
        let named = |root: &Json, key: &str| root.get(key).as_str().map(StringId::new);
        if let Some(state) = named(root, "GameState")
            && !has_state(world, state)
        {
            self.dropped.insert(format!(
                "game state '{state}': not a state of this game; the game starts in its initial state"
            ));
            root.erase("GameState");
            root.erase("GamePause");
        }
        if let Some(pause) = named(root, "GamePause")
            && !world
                .resource::<GameState>()
                .is_some_and(|states| states.has_pause(pause))
        {
            self.dropped.insert(format!(
                "game pause '{pause}': not a pause of this game; the game starts unpaused"
            ));
            root.erase("GamePause");
        }
    }

    fn drop_from_members(
        &mut self,
        members: &mut Json,
        what: &str,
        find_type: impl Fn(&str) -> Option<&'static TypeInfo>,
        check: impl Fn(&str, &Json) -> Result<()>,
    ) {
        members.members_mut().retain(|name, fields| {
            let Some(info) = find_type(name) else {
                self.dropped
                    .insert(format!("{name}: no such {what} in this build"));
                return false;
            };
            self.drop_untaken_fields(info, fields, |fields| check(name, fields));
            true
        });
    }

    fn drop_untaken_fields(
        &mut self,
        info: &TypeInfo,
        fields: &mut Json,
        check: impl Fn(&Json) -> Result<()>,
    ) {
        let name = info.name;
        if !fields.is_object() {
            self.dropped
                .insert(format!("{name}: not an object of fields"));
            *fields = Json::object();
            return;
        }
        if check(fields).is_ok() {
            return;
        }
        fields.members_mut().retain(|key, value| {
            if info.fields.iter().all(|field| field.key != key) {
                self.dropped
                    .insert(format!("{name}.{key}: no such field in this build"));
                return false;
            }
            let taken = check(&only(key, value));
            if let Err(error) = &taken {
                self.dropped.insert(format!("{name}.{key}: {error}"));
            }
            taken.is_ok()
        });
    }
}

fn only(key: &str, value: &Json) -> Json {
    let mut object = Json::object();
    object.set(key, value.clone());
    object
}
