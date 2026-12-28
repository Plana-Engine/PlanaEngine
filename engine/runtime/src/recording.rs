//! A play as a file (`.replay.json`): what the world was made from, and everything that came in from outside since.

use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::person_id::PersonId;
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::player::MAX_PLAYER_SLOTS;
use plana_gameplay::save_game::{SaveSlotItem, check_tick};
use plana_world::scene::edits::SceneEditSet;

use crate::input_log::{InputLog, OtherPlayersLog};

const SCHEMA_VERSION: u64 = 6;

/// Who plays where no profile says it, so that such runs come out the same.
pub const DEFAULT_PERSON: PersonId = PersonId(Uuid {
    high: 0x9A0C_5F2E_7B1D_4C38,
    low: 0x8E61_D3A4_F05B_2C97,
});

/// What the world was made from when the recording began.
#[derive(Clone, Debug)]
pub struct RecordedStart {
    pub tick: u64,
    /// `None` for a scene made empty.
    pub scene_path: Option<String>,
    pub scene: Json,
    pub instance_edits: SceneEditSet,
    /// The save game or Fast Restart that was loaded into the scene.
    pub save: Option<Json>,
    pub ui_screens: Vec<String>,
    /// The file of every tuning, by name.
    pub tuning: Json,
    pub random_seed: u64,
    pub local_players: u32,
    /// Who played at slot 0.
    pub person: PersonId,
    pub game_state: Option<StringId>,
    pub game_pause: Option<StringId>,
    pub save_slots: Vec<SaveSlotItem>,
    /// The game resources that outlive a scene.
    pub kept_resources: Json,
}

/// What code outside the game did to it, and a replay does again.
#[derive(Clone, Debug)]
pub enum OutsideChange {
    Request { name: String, fields: Json },
    Tuning { name: String, change: TuningChange },
}

#[derive(Clone, Debug)]
pub enum TuningChange {
    /// Only the fields named.
    Patch(Json),
    /// A tuning file; what it does not name goes back to the default.
    File(Json),
}

/// Something that happened before the tick `tick` of a recording.
#[derive(Clone, Debug)]
pub struct AtTick<T> {
    pub tick: u64,
    pub what: T,
}

#[derive(Clone, Debug)]
pub struct PlayRecording {
    pub start: RecordedStart,
    pub ticks: InputLog,
    pub other_players: OtherPlayersLog,
    pub replayed_changes: Vec<AtTick<OutsideChange>>,
    pub unreplayable_changes: Vec<AtTick<String>>,
    pub tick_sec: f64,
    /// `None` for a run without a game.
    pub game: Option<String>,
    /// By path, as 16 hexadecimal digits.
    pub prefab_hashes: Json,
    pub end_state_hash: Option<String>,
    /// What the hash was made of, to name what a replay ends with instead.
    pub end_state: Option<Json>,
}

pub fn unreplayable_changes_to_json(changes: &[AtTick<String>]) -> Json {
    let to_json =
        |change: &AtTick<String>| json_object! { "Tick": change.tick, "Change": &change.what };
    Json::Array(changes.iter().map(to_json).collect())
}

impl AtTick<OutsideChange> {
    fn to_json(&self) -> Json {
        let tick = self.tick;
        match &self.what {
            OutsideChange::Request { name, fields } => {
                json_object! { "Tick": tick, "Request": name, "Fields": fields.clone() }
            }
            OutsideChange::Tuning { name, change } => {
                let (key, value) = match change {
                    TuningChange::Patch(values) => ("Patch", values),
                    TuningChange::File(file) => ("Replace", file),
                };
                let mut json = json_object! { "Tick": tick, "Domain": name };
                json.set(key, value.clone());
                json
            }
        }
    }

    fn read(reader: &JsonObjectReader) -> Result<Self> {
        let what = if let Some(name) = reader.get("Request")? {
            let fields = object(reader, "Fields")?;
            OutsideChange::Request { name, fields }
        } else {
            let name = reader.required("Domain")?;
            let change = if reader.has("Replace") {
                TuningChange::File(object(reader, "Replace")?)
            } else {
                TuningChange::Patch(object(reader, "Patch")?)
            };
            OutsideChange::Tuning { name, change }
        };
        let tick = reader.required("Tick")?;
        Ok(Self { tick, what })
    }
}

fn object(reader: &JsonObjectReader, key: &str) -> Result<Json> {
    match reader.find(key) {
        Some(value) if value.is_object() => Ok(value.clone()),
        Some(_) => Err(reader.error(key, "must be an object")),
        None => Err(reader.error(key, "is required")),
    }
}

impl RecordedStart {
    fn read(reader: &JsonObjectReader) -> Result<Self> {
        let name = |key| -> Result<Option<StringId>> {
            let name: Option<String> = reader.get(key)?;
            Ok(name.and_then(|name| StringId::named(&name)))
        };
        let scene_path: String = reader.required("ScenePath")?;
        let local_players = reader.get_or("StartLocalPlayers", 1)?;
        if !(1..=MAX_PLAYER_SLOTS as u32).contains(&local_players) {
            let expected = format!("must be 1 to {MAX_PLAYER_SLOTS}");
            return Err(reader.error("StartLocalPlayers", expected));
        }
        let person = match reader.get::<String>("StartPerson")? {
            Some(text) => PersonId::parse(&text)
                .ok_or_else(|| reader.error("StartPerson", format!("'{text}' is not a Uuid")))?,
            None => DEFAULT_PERSON,
        };
        let save_slots = match reader.find("StartSaveSlots") {
            Some(slots) => <Vec<SaveSlotItem>>::from_json(slots, FieldFilter::All)
                .map_err(|error| reader.error("StartSaveSlots", error))?,
            None => Vec::new(),
        };
        Ok(Self {
            tick: check_tick(reader, "StartTick", reader.required("StartTick")?)?,
            scene_path: Some(scene_path).filter(|path| !path.is_empty()),
            scene: object(reader, "StartScene")?,
            instance_edits: SceneEditSet::from_json(&object(reader, "StartInstanceEdits")?)
                .map_err(|error| reader.error("StartInstanceEdits", error))?,
            save: reader
                .find("StartSave")
                .filter(|save| !save.is_null())
                .cloned(),
            ui_screens: reader.get_or_default("StartUiScreens")?,
            tuning: object(reader, "Tuning")?,
            random_seed: reader.required("RandomSeed")?,
            local_players,
            person,
            game_state: name("StartGameState")?,
            game_pause: name("StartGamePause")?,
            save_slots,
            kept_resources: reader
                .find("StartKeptResources")
                .cloned()
                .unwrap_or_else(Json::object),
        })
    }
}

impl PlayRecording {
    pub fn to_json(&self) -> Json {
        let start = &self.start;
        let replayed = self.replayed_changes.iter();
        let mut root = json_object! {
            "SchemaVersion": SCHEMA_VERSION,
            "ScenePath": start.scene_path.as_deref().unwrap_or_default(),
            "StartScene": start.scene.clone(),
            "StartInstanceEdits": start.instance_edits.to_json(),
            "StartSave": start.save.clone().unwrap_or(Json::Null),
            "StartUiScreens": start.ui_screens.clone(),
            "Tuning": start.tuning.clone(),
            "RandomSeed": start.random_seed,
            "StartGameState": start.game_state.map_or("", StringId::text),
            "StartGamePause": start.game_pause.map_or("", StringId::text),
            "StartSaveSlots": start.save_slots.to_json(FieldFilter::All),
            "StartKeptResources": start.kept_resources.clone(),
            "FixedTimestepSec": self.tick_sec,
            "StartTick": start.tick,
            "StartLocalPlayers": start.local_players,
            "StartPerson": start.person.to_string(),
            "TickCount": self.ticks.tick_count(),
            "GameModule": self.game.as_deref().unwrap_or_default(),
            "EndStateHash": self.end_state_hash.as_deref().unwrap_or_default(),
            "EndState": self.end_state.clone().unwrap_or(Json::Null),
            "UnreplayableChanges": unreplayable_changes_to_json(&self.unreplayable_changes),
            "ReplayedChanges": Json::Array(replayed.map(AtTick::to_json).collect()),
            "Ticks": self.ticks.to_json(self.tick_sec),
            "OtherPlayerTicks": self.other_players.to_json(self.tick_sec),
            "Prefabs": self.prefab_hashes.clone(),
        };
        if self.ticks.is_full() {
            root.set("Truncated", true);
        }
        root
    }

    pub fn from_json(root: &Json) -> Result<Self> {
        read_object_allowing_unknown(root, "replay file", |reader| {
            let version: u64 = reader.required("SchemaVersion")?;
            if version != SCHEMA_VERSION {
                bail!(
                    "replay file: SchemaVersion {version} is not supported (this build reads {SCHEMA_VERSION})"
                );
            }
            let tick_sec = reader.required("FixedTimestepSec")?;
            let Some(ticks) = reader.find("Ticks") else {
                return Err(reader.error("Ticks", "is required"));
            };
            let ticks = InputLog::from_json(ticks, tick_sec).context("replay file")?;
            if ticks.is_empty() {
                bail!("replay file: no ticks");
            }
            let other_players = match reader.find("OtherPlayerTicks") {
                Some(ticks) => {
                    OtherPlayersLog::from_json(ticks, tick_sec).context("replay file")?
                }
                None => OtherPlayersLog::default(),
            };
            Ok(Self {
                start: RecordedStart::read(reader)?,
                ticks,
                other_players,
                replayed_changes: reader.array("ReplayedChanges", AtTick::read)?,
                unreplayable_changes: reader.array("UnreplayableChanges", |change| {
                    Ok(AtTick {
                        tick: change.required("Tick")?,
                        what: change.required("Change")?,
                    })
                })?,
                tick_sec,
                game: reader
                    .get::<String>("GameModule")?
                    .filter(|game| !game.is_empty()),
                prefab_hashes: reader.find("Prefabs").cloned().unwrap_or_else(Json::object),
                end_state_hash: reader
                    .get::<String>("EndStateHash")?
                    .filter(|hash| !hash.is_empty()),
                end_state: reader
                    .find("EndState")
                    .filter(|state| state.is_object())
                    .cloned(),
            })
        })
    }
}
