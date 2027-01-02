//! Save slots, and the file that holds a saved game or the game across a restart of the engine.

mod dropping;
mod reading;
mod writing;

use plana_core::asset_path::{Scene, ScenePath, check_form};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::names::file_name;
use plana_core::names::is_file_name_character;
use plana_core::person_id::PersonId;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::FieldFilter;
use plana_core::schema_upgrade::SchemaUpgradeStep;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey};
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::{MessageWriter, ResMut, Taker};
use plana_world::world::resources::ResourceSetter;
use plana_world::world::{Message, Request, World};
use plana_world::{Component, NamedEnum, Reflect, Resource};

pub use self::reading::{save_game_from_json, save_game_from_json_with};
pub use self::writing::{fast_restart_to_json, save_game_to_json};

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
    /// Why it failed, if it did
    pub error: Option<String>,
}
impl Message for SaveSlotResultMessage {}

impl SaveSlotResultMessage {
    pub fn succeeded(&self) -> bool {
        self.error.is_none()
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
    /// What became of a request; without it only the list changed
    pub result: Option<SaveSlotResultMessage>,
}
impl Request for SaveSlotsUpdateRequest {}

/// Save files keep this entity and its children
#[derive(Clone, Debug, Reflect, Component)]
pub struct Saved {
    /// False says that it starts over on purpose: after loading it is as its scene has it, or gone when the game spawned
    /// it
    #[field(default = true)]
    pub kept: bool,
}

impl Saved {
    /// The entities that save files keep, without their children.
    pub fn roots(world: &World) -> Vec<EntityId> {
        let marked = world.query::<(EntityId, &Saved)>();
        let kept = marked.iter().filter(|(_, saved)| saved.kept);
        kept.map(|(entity, _)| entity).collect()
    }
}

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
        if let Some(result) = update.result {
            results.write(result);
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
    let slot = StringId::new(file_name(name));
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
    pub scene_name: String,
    pub required_game_module: Option<String>,
    pub tick: u64,
    pub scene_edits: Json,
}

#[derive(Clone, Debug)]
pub struct FastRestartRun {
    pub tick: u64,
    pub game_sec: f64,
    /// Ticks in which the scene played.
    pub scene_ticks: u32,
    pub random_seed: u64,
    pub paused: bool,
    pub local_players: u32,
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
    /// What the systems were asked for and did not take yet, as `World::waiting_requests_to_json` gives it.
    pub waiting_requests: Json,
    pub open_screens: Vec<String>,
}

impl Default for FastRestartRun {
    fn default() -> Self {
        Self {
            tick: 0,
            game_sec: 0.0,
            scene_ticks: 0,
            random_seed: 0,
            paused: false,
            local_players: 1,
            play_start: None,
            new_scene_name: None,
            scene_edits: Json::object(),
            unsaved_tuning: Json::object(),
            unsaved_particle_effects: Json::object(),
            unsaved_materials: Json::object(),
            waiting_requests: Json::Array(Vec::new()),
            open_screens: Vec::new(),
        }
    }
}

impl FastRestartRun {
    fn write(&self, root: &mut Json) {
        root.set("tick", self.tick);
        root.set("game_sec", self.game_sec);
        root.set("scene_ticks", self.scene_ticks);
        root.set("random_seed", self.random_seed);
        root.set("paused", self.paused);
        root.set("local_players", self.local_players);
        root.set("played", self.play_start.is_some());
        root.set(
            "new_scene_name",
            self.new_scene_name.clone().unwrap_or_default(),
        );
        root.set("scene_edits", self.scene_edits.clone());
        if let Some(start) = &self.play_start {
            root.set("play_start_scene", start.scene.clone().unwrap_or_default());
            root.set("play_start_scene_name", start.scene_name.clone());
            root.set(
                "play_start_game_module",
                start.required_game_module.clone().unwrap_or_default(),
            );
            root.set("play_start_tick", start.tick);
            root.set("play_start_scene_edits", start.scene_edits.clone());
        }
        root.set("unsaved_tuning", self.unsaved_tuning.clone());
        root.set(
            "unsaved_particle_effects",
            self.unsaved_particle_effects.clone(),
        );
        root.set("unsaved_materials", self.unsaved_materials.clone());
        root.set("waiting_requests", self.waiting_requests.clone());
        root.set("open_screens", self.open_screens.clone());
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
            scene: text("play_start_scene")?,
            scene_name: reader.get_or_default("play_start_scene_name")?,
            required_game_module: text("play_start_game_module")?,
            tick: check_tick(
                reader,
                "play_start_tick",
                reader.get_or_default("play_start_tick")?,
            )?,
            scene_edits: object("play_start_scene_edits"),
        };
        let played: bool = reader.get_or_default("played")?;
        Ok(Self {
            tick: check_tick(reader, "tick", reader.get_or_default("tick")?)?,
            game_sec: reader.get_or_default("game_sec")?,
            scene_ticks: reader.get_or_default("scene_ticks")?,
            random_seed: reader.get_or_default("random_seed")?,
            paused: reader.get_or_default("paused")?,
            local_players: reader.get_or("local_players", 1)?,
            play_start: played.then_some(play_start),
            new_scene_name: text("new_scene_name")?,
            scene_edits: object("scene_edits"),
            unsaved_tuning: object("unsaved_tuning"),
            unsaved_particle_effects: object("unsaved_particle_effects"),
            unsaved_materials: object("unsaved_materials"),
            waiting_requests: reader.find("waiting_requests").cloned().unwrap_or_default(),
            open_screens: reader.get_or_default("open_screens")?,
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
    pub scene: Option<ScenePath>,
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
