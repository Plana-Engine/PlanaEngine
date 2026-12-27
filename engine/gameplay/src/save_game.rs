//! Save slots, and the file that holds a saved game or the game across a restart of the engine.

use std::collections::BTreeSet;

use plana_core::asset_path::{Scene, ScenePath, check_form};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::names::is_file_name_character;
use plana_core::person_id::PersonId;
use plana_core::reader::{JsonObjectReader, read_object};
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

pub const SLOT_FILE_SUFFIX: &str = ".save.json";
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
    pub fn filter(self) -> FieldFilter {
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

/// The highest tick a file can name: millions of years of play, and far from where counting on would overflow.
pub const LATEST_TICK: u64 = 1 << 53;

pub fn check_tick(reader: &JsonObjectReader, key: &str, tick: u64) -> Result<u64> {
    if tick > LATEST_TICK {
        return Err(reader.error(key, format!("must be at most {LATEST_TICK}")));
    }
    Ok(tick)
}

/// Where the play began, which stopping it goes back to.
#[derive(Clone, Debug)]
pub struct SavedPlayStart {
    /// `None` for a scene that has no file yet.
    pub scene: Option<String>,
    pub tick: u64,
    pub scene_edits: Json,
}

#[derive(Clone, Debug)]
pub struct FastRestartRun {
    pub tick: u64,
    pub random_seed: u64,
    pub paused: bool,
    /// `None` before the first tick of a play.
    pub play_start: Option<SavedPlayStart>,
    /// Of a scene that has no file yet.
    pub new_scene_name: Option<String>,
    pub scene_edits: Json,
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
            play_start: None,
            new_scene_name: None,
            scene_edits: Json::object(),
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
        root.set("Played", self.play_start.is_some());
        root.set(
            "NewSceneName",
            self.new_scene_name.clone().unwrap_or_default(),
        );
        root.set("SceneEdits", self.scene_edits.clone());
        if let Some(start) = &self.play_start {
            root.set("PlayStartScene", start.scene.clone().unwrap_or_default());
            root.set("PlayStartTick", start.tick);
            root.set("PlayStartSceneEdits", start.scene_edits.clone());
        }
        root.set("UnsavedTuning", self.unsaved_tuning.clone());
        root.set(
            "UnsavedParticleEffects",
            self.unsaved_particle_effects.clone(),
        );
        root.set("UnsavedMaterials", self.unsaved_materials.clone());
    }

    fn read(reader: &JsonObjectReader) -> Result<Self> {
        let object = |key| {
            let value = reader.find(key);
            value.cloned().unwrap_or_else(Json::object)
        };
        let text = |key| -> Result<Option<String>> {
            let text: Option<String> = reader.get(key)?;
            Ok(text.filter(|text| !text.is_empty()))
        };
        let play_start = SavedPlayStart {
            scene: text("PlayStartScene")?,
            tick: check_tick(
                reader,
                "PlayStartTick",
                reader.get_or_default("PlayStartTick")?,
            )?,
            scene_edits: object("PlayStartSceneEdits"),
        };
        let played: bool = reader.get_or_default("Played")?;
        Ok(Self {
            tick: check_tick(reader, "Tick", reader.get_or_default("Tick")?)?,
            random_seed: reader.get_or_default("RandomSeed")?,
            paused: reader.get_or_default("Paused")?,
            play_start: played.then_some(play_start),
            new_scene_name: text("NewSceneName")?,
            scene_edits: object("SceneEdits"),
            unsaved_tuning: object("UnsavedTuning"),
            unsaved_particle_effects: object("UnsavedParticleEffects"),
            unsaved_materials: object("UnsavedMaterials"),
        })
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
    pub game_state: Option<StringId>,
    /// Only a Fast Restart comes back paused.
    pub game_pause: Option<StringId>,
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
    let dropped = match scope {
        SaveScope::Game => Vec::new(),
        SaveScope::FastRestart => Dropper::drop_unknown(&mut root, world),
    };
    read_object(&root, "save", |reader| {
        let contents = read_contents(reader, world, scope)?;
        Ok(SaveContents {
            dropped,
            ..contents
        })
    })
}

fn read_contents(
    reader: &JsonObjectReader,
    world: &World,
    scope: SaveScope,
) -> Result<SaveContents> {
    let mut contents = SaveContents {
        scope,
        uuid_counter: reader.get_or_default("UuidCounter")?,
        ..SaveContents::default()
    };
    reader.skip("SchemaVersion");
    if scope == SaveScope::FastRestart {
        reader.skip("Scope");
        let pause: String = reader.get_or_default("GamePause")?;
        contents.game_pause = StringId::named(&pause);
        contents.run = FastRestartRun::read(reader)?;
    }

    let scene: String = reader.required("Scene")?;
    scope
        .check_scene(&scene)
        .context(format!("save.Scene '{scene}'"))?;
    contents.scene = ScenePath::from_text(scene);
    let state: String = reader.get_or_default("GameState")?;
    contents.game_state = StringId::named(&state);
    if contents
        .game_state
        .is_some_and(|state| !has_state(world, state))
    {
        bail!("save.GameState: '{state}' is not a state of this game");
    }
    let resources = reader.find("GameResources").cloned();
    contents.game_resources = world
        .read_game_resources(&resources.unwrap_or_else(Json::object), scope.filter())
        .context("save")?;
    contents.entities = reader.array("Entities", |entity| read_entity(entity, world, scope))?;
    check_entities(&contents.entities, world, scope)?;
    contents.players = read_players(reader, &contents.entities)?;
    Ok(contents)
}

fn has_state(world: &World, state: StringId) -> bool {
    world
        .resource::<GameState>()
        .is_some_and(|states| states.has(state))
}

fn read_uuid(reader: &JsonObjectReader, key: &str) -> Result<Uuid> {
    let text: String = reader.required(key)?;
    Uuid::parse(&text)
        .filter(|uuid| uuid.is_valid())
        .ok_or_else(|| reader.error(key, format!("'{text}' is not a Uuid")))
}

fn read_entity(reader: &JsonObjectReader, world: &World, scope: SaveScope) -> Result<SavedEntity> {
    let mut entity = SavedEntity {
        uuid: read_uuid(reader, "Uuid")?,
        name: reader.get_or_default("Name")?,
        components: Json::object(),
        engine_state: Json::object(),
        spawned_at_runtime: reader.get_or_default("SpawnedAtRuntime")?,
    };
    let Some(components) = reader.find("Components") else {
        return Ok(entity);
    };
    if !components.is_object() {
        return Err(reader.error("Components", "must be an object"));
    }
    for (name, fields) in components.members() {
        let pool = world
            .pool_by_name(name)
            .filter(|&pool| scope.keeps_engine_state(pool));
        if let Some(pool) = pool {
            pool.patched(EntityId::default(), fields, FieldFilter::All)
                .map_err(|error| reader.error("Components", error))?;
            entity.engine_state.set(name, fields.clone());
        } else {
            entity.components.set(name, fields.clone());
        }
    }
    Ok(entity)
}

/// Whether a world takes these entities, tried in a world of its own.
fn check_entities(entities: &[SavedEntity], world: &World, scope: SaveScope) -> Result<()> {
    let mut staging = World::new(world.entities().seed());
    world.register_components_in(&mut staging);
    staging.prefabs = world.prefabs.clone();
    for (index, entity) in entities.iter().enumerate() {
        let path = format!("save.Entities[{index}]");
        let Some(staged) = staging.spawn_with_uuid(&entity.name, entity.uuid) else {
            bail!("{path}: Uuid {} is saved twice", entity.uuid);
        };
        staging
            .patch_components_json(staged, &entity.components, scope.filter())
            .map_err(|error| Error::invalid(format!("{path}: {error}")))?;
    }
    staging
        .check_all_rules()
        .context("save.Entities break component rules")
}

fn read_players(save: &JsonObjectReader, entities: &[SavedEntity]) -> Result<Vec<SavedPlayer>> {
    let mut persons = BTreeSet::new();
    let mut slots = BTreeSet::new();
    save.array("Players", |reader| {
        let person: String = reader.get_or_default("Person")?;
        let slot: Option<u32> = reader.get_nullable("Slot")?;
        if person.is_empty() && slot.is_none() {
            return Err(reader.error("Slot", "needs a person or a slot"));
        }
        if let Some(slot) = slot
            && (slot as usize >= MAX_PLAYER_SLOTS || !slots.insert(slot))
        {
            let problem = format!("{slot} is not a free slot below {MAX_PLAYER_SLOTS}");
            return Err(reader.error("Slot", problem));
        }
        let person = if person.is_empty() {
            None
        } else {
            let not_a_person =
                || reader.error("Person", format!("'{person}' is not a person's Uuid"));
            Some(PersonId::parse(&person).ok_or_else(not_a_person)?)
        };
        if let Some(person) = person
            && !persons.insert(person.to_string())
        {
            return Err(reader.error("Person", format!("{person} is saved twice")));
        }
        let controlled = read_uuid(reader, "Controlled")?;
        if entities.iter().all(|entity| entity.uuid != controlled) {
            return Err(reader.error("Controlled", format!("{controlled} is not a saved entity")));
        }
        Ok(SavedPlayer {
            person,
            slot,
            controlled,
        })
    })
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
