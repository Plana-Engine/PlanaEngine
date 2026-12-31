//! A play as a file (`.replay.json`): what the world was made from, and everything that came in from outside since.

use std::fmt;
use std::rc::Rc;
use std::sync::Arc;

use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::hash::hash_bytes64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::person_id::PersonId;
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::player::MAX_PLAYER_SLOTS;
use plana_gameplay::save_game::{SaveSlotItem, check_tick};
use plana_world::prefab::authoring::EditedScene;
use plana_world::scene::edits::SceneEditSet;

use crate::input_log::{InputLog, OtherPlayersLog};
use crate::level_file::LevelFile;

const SCHEMA_VERSION: u64 = 7;

/// Who plays where no profile says it, so that such runs come out the same.
pub const DEFAULT_PERSON: PersonId = PersonId(Uuid {
    high: 0x9A0C_5F2E_7B1D_4C38,
    low: 0x8E61_D3A4_F05B_2C97,
});

pub(crate) fn hash_to_text(hash: u64) -> String {
    format!("fnv1a64:{hash:016x}")
}

/// The text of a scene with all its entities: in memory, or in the file of the level that the play began from.
#[derive(Clone)]
pub(crate) enum SceneText {
    InMemory(Arc<String>),
    InLevel(Rc<LevelFile>),
}

impl SceneText {
    pub fn read(&self) -> Result<Arc<String>> {
        match self {
            Self::InMemory(text) => Ok(text.clone()),
            Self::InLevel(level) => level.read_scene_text().map(Arc::new),
        }
    }
    fn hash(&self) -> Result<String> {
        Ok(hash_to_text(hash_bytes64(self.read()?.as_bytes())))
    }
}
impl SceneText {
    pub fn is_same(&self, other: &Self) -> bool {
        match (self, other) {
            (Self::InMemory(a), Self::InMemory(b)) => a == b,
            (Self::InLevel(a), Self::InLevel(b)) => Rc::ptr_eq(a, b),
            _ => false,
        }
    }
}
impl Default for SceneText {
    fn default() -> Self {
        Self::InMemory(Arc::default())
    }
}
impl From<String> for SceneText {
    fn from(mut text: String) -> Self {
        text.shrink_to_fit();
        Self::InMemory(Arc::new(text))
    }
}
impl fmt::Debug for SceneText {
    fn fmt(&self, form: &mut fmt::Formatter) -> fmt::Result {
        form.write_str(match self {
            Self::InMemory(_) => "the text of a scene",
            Self::InLevel(_) => "the text of a scene in its level file",
        })
    }
}

/// A scene that is kept for as long as the play goes on: the text of a large one takes a fraction of the memory.
#[derive(Clone, Debug)]
pub struct KeptScene {
    pub(crate) text: SceneText,
    pub instance_edits: SceneEditSet,
}

impl From<EditedScene> for KeptScene {
    fn from(edited: EditedScene) -> Self {
        Self {
            text: edited.scene.to_canonical_text().into(),
            instance_edits: edited.instance_edits,
        }
    }
}

impl KeptScene {
    pub fn read(&self) -> Result<Json> {
        Json::parse(self.text.read()?.as_bytes())
    }
}

/// A scene file as it was, and the edits it did not have yet.
#[derive(Clone, Debug)]
pub struct SceneAndEdits {
    /// `None` for a scene made empty.
    pub path: Option<String>,
    /// Of a scene made empty; that of a file is in the file.
    pub name: String,
    pub(crate) text: SceneText,
    pub edits: SceneEditSet,
}

impl SceneAndEdits {
    /// `read_file` gives the text of a scene as its file has it now.
    fn read(
        reader: &JsonObjectReader,
        read_file: impl FnOnce(&str) -> Result<SceneText>,
    ) -> Result<Self> {
        let path: String = reader.required("scene_path")?;
        let path = Some(path).filter(|path| !path.is_empty());
        let hash: String = reader.required("start_scene_hash")?;
        let edits = SceneEditSet::from_json(&object(reader, "start_scene_edits")?)
            .map_err(|error| reader.error("start_scene_edits", error))?;
        let text = match &path {
            Some(path) => read_file(path).context("replay file: scene_path")?,
            None => SceneText::default(),
        };
        if text.hash()? != hash {
            let path = path.unwrap_or_default();
            return Err(Error::refused(format!(
                "scene '{path}' changed since the replay was recorded, and a replay runs only in the scene it was \
                 recorded in; bring back that version of the scene, or record the play again"
            )));
        }
        Ok(Self {
            path,
            name: reader.get_or_default("start_scene_name")?,
            text,
            edits,
        })
    }
}

/// What the world was made from when the recording began.
#[derive(Clone, Debug)]
pub struct RecordedStart {
    pub tick: u64,
    pub game_sec: f64,
    /// Of the scene, whose Fast Restart may have been loaded.
    pub scene_ticks: u32,
    pub scene: SceneAndEdits,
    /// The save game or Fast Restart that was loaded into the scene.
    pub save: Option<Json>,
    pub ui_screens: Vec<String>,
    /// The file of every tuning, by name.
    pub tuning: Json,
    pub random_seed: u64,
    /// Before the scene was loaded.
    pub uuid_counter: u64,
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
}

pub fn unreplayable_changes_to_json(changes: &[AtTick<String>]) -> Json {
    let to_json =
        |change: &AtTick<String>| json_object! { "tick": change.tick, "change": &change.what };
    Json::Array(changes.iter().map(to_json).collect())
}

impl AtTick<OutsideChange> {
    fn to_json(&self) -> Json {
        let tick = self.tick;
        match &self.what {
            OutsideChange::Request { name, fields } => {
                json_object! { "tick": tick, "request": name, "fields": fields.clone() }
            }
            OutsideChange::Tuning { name, change } => {
                let (key, value) = match change {
                    TuningChange::Patch(values) => ("patch", values),
                    TuningChange::File(file) => ("replace", file),
                };
                let mut json = json_object! { "tick": tick, "domain": name };
                json.set(key, value.clone());
                json
            }
        }
    }

    fn read(reader: &JsonObjectReader) -> Result<Self> {
        let what = if let Some(name) = reader.get("request")? {
            let fields = object(reader, "fields")?;
            OutsideChange::Request { name, fields }
        } else {
            let name = reader.required("domain")?;
            let change = if reader.has("replace") {
                TuningChange::File(object(reader, "replace")?)
            } else {
                TuningChange::Patch(object(reader, "patch")?)
            };
            OutsideChange::Tuning { name, change }
        };
        let tick = reader.required("tick")?;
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
    fn read(
        reader: &JsonObjectReader,
        read_file: impl FnOnce(&str) -> Result<SceneText>,
    ) -> Result<Self> {
        let name = |key| -> Result<Option<StringId>> {
            let name: Option<String> = reader.get(key)?;
            Ok(name.and_then(|name| StringId::named(&name)))
        };
        let local_players = reader.get_or("start_local_players", 1)?;
        if !(0..=MAX_PLAYER_SLOTS as u32).contains(&local_players) {
            let expected = format!("must be 0 to {MAX_PLAYER_SLOTS}");
            return Err(reader.error("start_local_players", expected));
        }
        let person = match reader.get::<String>("start_person")? {
            Some(text) => PersonId::parse(&text)
                .ok_or_else(|| reader.error("start_person", format!("'{text}' is not a Uuid")))?,
            None => DEFAULT_PERSON,
        };
        let save_slots = match reader.find("start_save_slots") {
            Some(slots) => <Vec<SaveSlotItem>>::from_json(slots, FieldFilter::All)
                .map_err(|error| reader.error("start_save_slots", error))?,
            None => Vec::new(),
        };
        Ok(Self {
            tick: check_tick(reader, "start_tick", reader.required("start_tick")?)?,
            game_sec: reader.get_or_default("start_game_sec")?,
            scene_ticks: reader.get_or_default("start_scene_ticks")?,
            scene: SceneAndEdits::read(reader, read_file)?,
            save: reader
                .find("start_save")
                .filter(|save| !save.is_null())
                .cloned(),
            ui_screens: reader.get_or_default("start_ui_screens")?,
            tuning: object(reader, "tuning")?,
            random_seed: reader.required("random_seed")?,
            uuid_counter: reader.get_or_default("start_uuid_counter")?,
            local_players,
            person,
            game_state: name("start_game_state")?,
            game_pause: name("start_game_pause")?,
            save_slots,
            kept_resources: reader
                .find("start_kept_resources")
                .cloned()
                .unwrap_or_else(Json::object),
        })
    }
}

impl PlayRecording {
    pub fn to_json(&self) -> Result<Json> {
        let start = &self.start;
        let replayed = self.replayed_changes.iter();
        let mut root = json_object! {
            "schema_version": SCHEMA_VERSION,
            "scene_path": start.scene.path.as_deref().unwrap_or_default(),
            "start_scene_name": &start.scene.name,
            "start_scene_hash": start.scene.text.hash()?,
            "start_scene_edits": start.scene.edits.to_json(),
            "start_save": start.save.clone().unwrap_or(Json::Null),
            "start_ui_screens": start.ui_screens.clone(),
            "tuning": start.tuning.clone(),
            "random_seed": start.random_seed,
            "start_uuid_counter": start.uuid_counter,
            "start_game_state": start.game_state.map_or("", StringId::text),
            "start_game_pause": start.game_pause.map_or("", StringId::text),
            "start_save_slots": start.save_slots.to_json(FieldFilter::All),
            "start_kept_resources": start.kept_resources.clone(),
            "fixed_timestep_sec": self.tick_sec,
            "start_tick": start.tick,
            "start_game_sec": start.game_sec,
            "start_scene_ticks": start.scene_ticks,
            "start_local_players": start.local_players,
            "start_person": start.person.to_string(),
            "tick_count": self.ticks.tick_count(),
            "game_module": self.game.as_deref().unwrap_or_default(),
            "end_state_hash": self.end_state_hash.as_deref().unwrap_or_default(),
            "unreplayable_changes": unreplayable_changes_to_json(&self.unreplayable_changes),
            "replayed_changes": Json::Array(replayed.map(AtTick::to_json).collect()),
            "ticks": self.ticks.to_json(self.tick_sec),
            "other_player_ticks": self.other_players.to_json(self.tick_sec),
            "prefabs": self.prefab_hashes.clone(),
        };
        if self.ticks.is_full() {
            root.set("truncated", true);
        }
        Ok(root)
    }

    pub(crate) fn from_json(
        root: &Json,
        read_file: impl FnOnce(&str) -> Result<SceneText>,
    ) -> Result<Self> {
        read_object_allowing_unknown(root, "replay file", |reader| {
            let version: u64 = reader.required("schema_version")?;
            if version != SCHEMA_VERSION {
                bail!(
                    "replay file: schema_version {version} is not supported (this build reads {SCHEMA_VERSION})"
                );
            }
            let tick_sec = reader.required("fixed_timestep_sec")?;
            let Some(ticks) = reader.find("ticks") else {
                return Err(reader.error("ticks", "is required"));
            };
            let ticks = InputLog::from_json(ticks, tick_sec).context("replay file")?;
            if ticks.is_empty() {
                bail!("replay file: no ticks");
            }
            let other_players = match reader.find("other_player_ticks") {
                Some(ticks) => {
                    OtherPlayersLog::from_json(ticks, tick_sec).context("replay file")?
                }
                None => OtherPlayersLog::default(),
            };
            Ok(Self {
                start: RecordedStart::read(reader, read_file)?,
                ticks,
                other_players,
                replayed_changes: reader.array("replayed_changes", AtTick::read)?,
                unreplayable_changes: reader.array("unreplayable_changes", |change| {
                    Ok(AtTick {
                        tick: change.required("tick")?,
                        what: change.required("change")?,
                    })
                })?,
                tick_sec,
                game: reader
                    .get::<String>("game_module")?
                    .filter(|game| !game.is_empty()),
                prefab_hashes: reader.find("prefabs").cloned().unwrap_or_else(Json::object),
                end_state_hash: reader
                    .get::<String>("end_state_hash")?
                    .filter(|hash| !hash.is_empty()),
            })
        })
    }
}
