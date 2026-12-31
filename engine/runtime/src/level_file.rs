//! A large level as its first tick divides it, in files: an index of all entities, and the values of each unit at a
//! place of its own. So a play begins with what is near, and what is far and unchanged needs no memory.

use std::cell::{Ref, RefCell};
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{Receiver, channel};
use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use log::{error, warn};
use plana_core::background;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::files::Files;
use plana_core::hash::{hash_bytes64, hash_string64, mix_bits};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_platform::file_system::{FileSystem, OpenFile};
use plana_world::entity::EntityId;
use plana_world::pool::Component;
use plana_world::world::{ParkedEntities, ParkedFiles, World};
use rayon::prelude::*;

/// Counts up when a level is divided or written in another way.
const FORM: u32 = 2;
const INDEX_NAME: &str = "index.json";
const VALUES_SUFFIX: &str = ".values";

/// The file with the values of all units.
struct ValuesFile {
    file: OpenFile,
    forms: ParkedFiles,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct Place {
    offset_bytes: u64,
    size_bytes: usize,
}

impl Place {
    fn to_json(self) -> Json {
        vec![self.offset_bytes, self.size_bytes as u64].into()
    }
    fn read(json: &Json) -> Result<Self> {
        let [Some(offset_bytes), Some(size_bytes)] = [&json[0], &json[1]].map(Json::as_u64) else {
            bail!("a place in the level file is broken");
        };
        Ok(Self {
            offset_bytes,
            size_bytes: size_bytes as usize,
        })
    }
}

/// The values of a unit as the play begins with them.
pub(crate) struct UnitFile {
    values: Arc<ValuesFile>,
    place: Place,
    entities: Vec<(EntityId, Uuid)>,
    components: Vec<String>,
    /// Whoever read it holds it.
    read: Mutex<Weak<ParkedEntities>>,
    is_broken: AtomicBool,
}

impl UnitFile {
    /// `None` when the disk fails.
    pub fn read(&self) -> Option<Arc<ParkedEntities>> {
        let mut read = self.read.lock().unwrap_or_else(PoisonError::into_inner);
        if let Some(read) = read.upgrade() {
            return Some(read);
        }
        let ValuesFile { file, forms } = &*self.values;
        let bytes = file.read_at(self.place.offset_bytes, self.place.size_bytes);
        let values = bytes.and_then(|bytes| forms.read(&bytes, self.entities.clone()));
        match values {
            Ok(values) => {
                let values = Arc::new(values);
                *read = Arc::downgrade(&values);
                Some(values)
            }
            Err(error) => {
                if !self.is_broken.swap(true, Ordering::Relaxed) {
                    error!("A part of the level cannot be read: {}", error.message);
                }
                None
            }
        }
    }
}

/// What is not as the file has it.
pub(crate) struct Difference {
    /// All that are left of the unit, and who came to it.
    entities: Vec<(EntityId, Uuid)>,
    changed: ParkedEntities,
}

/// A unit that is out of the world.
#[derive(Clone)]
pub(crate) enum ParkedUnit {
    InMemory(Arc<ParkedEntities>),
    InFile(Arc<UnitFile>, Option<Arc<Difference>>),
}

impl ParkedUnit {
    pub fn read(&self) -> Option<Arc<ParkedEntities>> {
        match self {
            Self::InMemory(parked) => Some(parked.clone()),
            Self::InFile(file, None) => file.read(),
            Self::InFile(file, Some(difference)) => {
                let Difference { entities, changed } = &**difference;
                let forms = &file.values.forms;
                let joined = forms.put_changes_on(&*file.read()?, changed, entities.clone());
                Some(Arc::new(joined))
            }
        }
    }
    pub fn file(&self) -> Option<&Arc<UnitFile>> {
        match self {
            Self::InMemory(_) => None,
            Self::InFile(file, _) => Some(file),
        }
    }
    /// The entities whose values are not only in the file.
    pub fn count_in_memory(&self) -> usize {
        match self {
            Self::InMemory(parked) => parked.with_uuids().len(),
            Self::InFile(_, difference) => {
                (difference.as_ref()).map_or(0, |it| it.changed.with_uuids().len())
            }
        }
    }
    pub fn holds(&self, entity: EntityId) -> bool {
        let entities = match self {
            Self::InMemory(parked) => parked.with_uuids(),
            Self::InFile(file, None) => &file.entities,
            Self::InFile(_, Some(difference)) => &difference.entities,
        };
        entities.iter().any(|(it, _)| *it == entity)
    }
    /// `false` only when none of them has the component.
    pub fn may_have<T: Component>(&self, world: &World) -> bool {
        match self {
            Self::InMemory(parked) => world.are_any_with::<T>(parked),
            Self::InFile(file, difference) => {
                file.components.iter().any(|it| it == T::NAME)
                    || difference
                        .as_ref()
                        .is_some_and(|it| world.are_any_with::<T>(&it.changed))
            }
        }
    }
    pub fn list_with<T: Component>(&self, world: &World) -> Vec<Uuid> {
        let read = self.may_have::<T>(world).then(|| self.read()).flatten();
        read.map_or_else(Vec::new, |parked| world.list_parked_with::<T>(&parked))
    }
}

/// Finds out in the background what of a parked unit has to stay in memory.
pub(crate) struct Comparison {
    pub unit: usize,
    pub parked: Arc<ParkedEntities>,
    result: Arc<OnceLock<Option<(ParkedUnit, Arc<ParkedEntities>)>>>,
}

impl Comparison {
    pub fn start(unit: usize, parked: Arc<ParkedEntities>, file: Arc<UnitFile>) -> Self {
        let result = Arc::new(OnceLock::new());
        let (found, now) = (result.clone(), parked.clone());
        background::spawn("level.compare", move || {
            let compared = file.read().map(|before| {
                let forms = &file.values.forms;
                let changed = forms.find_changed(&now, &before);
                let is_same = changed.is_empty() && now.with_uuids() == &file.entities[..];
                let difference = (!is_same).then(|| {
                    Arc::new(Difference {
                        entities: now.with_uuids().to_vec(),
                        changed: forms.pick(&now, &|entity| changed.contains(&entity)),
                    })
                });
                (ParkedUnit::InFile(file.clone(), difference), before)
            });
            drop(now);
            let _ = found.set(compared);
        });
        Self {
            unit,
            parked,
            result,
        }
    }
    pub fn is_done(&self) -> bool {
        self.result.get().is_some()
    }
    /// How the unit stays parked, and its values as the file has them.
    pub fn take(&self) -> Option<(ParkedUnit, Arc<ParkedEntities>)> {
        self.result.get()?.clone()
    }
}

/// What a level file is good for: a level whose files, prefabs and assets are the same.
#[derive(Clone, Debug, PartialEq)]
pub(crate) struct LevelStamp {
    pub scene: u64,
    pub assets: u64,
    pub components: u64,
}

impl LevelStamp {
    pub fn of_components(forms: &ParkedFiles) -> u64 {
        hash_string64(&format!("{FORM}\n{}", forms.describe()))
    }
    fn to_text(&self) -> String {
        let all = mix_bits(mix_bits(mix_bits(self.scene) ^ self.assets) ^ self.components);
        format!("{all:016x}")
    }
}

/// Everything that a file gets, taken out of the world so that a thread in the background can write it.
pub(crate) struct LevelDraft {
    pub stamp: LevelStamp,
    /// What the play reads again beside the values: names, the units and the far view.
    pub index: Json,
    /// In the order of their places in the world.
    pub entities: Vec<EntityId>,
    /// The last one is what is always there.
    pub units: Vec<Arc<ParkedEntities>>,
    pub scene_text: Arc<String>,
    pub forms: ParkedFiles,
}

/// Writes one after the other and knows where each is.
#[derive(Default)]
struct ValuesWriter(Vec<u8>);

impl ValuesWriter {
    fn add(&mut self, bytes: &[u8]) -> Json {
        let place = Place {
            offset_bytes: self.0.len() as u64,
            size_bytes: bytes.len(),
        };
        self.0.extend(bytes);
        place.to_json()
    }
}

pub(crate) type WriteFile<'a> = &'a dyn Fn(&str, &[u8]) -> Result<()>;

impl LevelDraft {
    /// `None` when it is not wanted any more.
    pub fn write(mut self, is_cancelled: &AtomicBool, write: WriteFile) -> Result<Option<String>> {
        let texts = self.units.par_iter().map(|unit| {
            let is_wanted = !is_cancelled.load(Ordering::Relaxed);
            is_wanted.then(|| self.forms.write(unit))
        });
        let texts: Option<Vec<_>> = texts.collect();
        let Some(texts) = texts else {
            return Ok(None);
        };
        let place_of: BTreeMap<_, _> = self.entities.iter().zip(0_u32..).collect();
        let mut values = ValuesWriter::default();
        let units = self.units.iter().zip(&texts).map(|(unit, text)| {
            let entities: Option<Vec<_>> = unit
                .entities()
                .map(|it| place_of.get(&it).copied())
                .collect();
            Some(json_object! {
                "values": values.add(text.as_bytes()),
                "entities": entities?,
                "components": self.forms.components_of(unit),
            })
        });
        let units: Option<Vec<_>> = units.collect();
        let units = units.ok_or_else(|| Error::invalid("a unit holds an unknown entity"))?;
        self.index.set("values", Json::Array(units));
        self.index
            .set("scene_text", values.add(self.scene_text.as_bytes()));
        let name = format!("{:016x}{VALUES_SUFFIX}", hash_bytes64(&values.0));
        self.index.set("file", name.clone());
        self.index.set("stamp", self.stamp.to_text());
        if is_cancelled.load(Ordering::Relaxed) {
            return Ok(None);
        }
        write(&name, &values.0)?;
        write(INDEX_NAME, self.index.to_compact_text().as_bytes())?;
        Ok(Some(name))
    }
}

/// A level that is written while the game runs on.
pub(crate) struct LevelWriting {
    is_cancelled: Arc<AtomicBool>,
    done: Receiver<bool>,
    /// What the units were when it began.
    pub units: Vec<Arc<ParkedEntities>>,
    pub stamp: LevelStamp,
}

impl LevelWriting {
    pub fn start(draft: LevelDraft, files: Arc<FileSystem>, folder: String) -> Self {
        let is_cancelled = Arc::new(AtomicBool::new(false));
        let (units, stamp) = (draft.units.clone(), draft.stamp.clone());
        let (tell, done) = channel();
        let cancelled = is_cancelled.clone();
        background::spawn("level.write", move || {
            let write =
                |name: &str, bytes: &[u8]| files.write_bytes(&format!("{folder}{name}"), bytes);
            let written = draft.write(&cancelled, &write);
            if let Ok(Some(values)) = &written {
                for passed in files.list(&folder, VALUES_SUFFIX) {
                    if !passed.ends_with(values) {
                        // Another engine that still has it open deletes it with its next level.
                        let _ = files.remove(&passed);
                    }
                }
            }
            if let Err(error) = &written {
                warn!(
                    "The level is read as a whole next time too: {}",
                    error.message
                );
            }
            let _ = tell.send(matches!(written, Ok(Some(_))));
        });
        Self {
            is_cancelled,
            done,
            units,
            stamp,
        }
    }
    /// Whether it was written, once that is known.
    pub fn take_result(&self) -> Option<bool> {
        self.done.try_recv().ok()
    }
}

impl Drop for LevelWriting {
    fn drop(&mut self) {
        self.is_cancelled.store(true, Ordering::Relaxed);
        // Nothing writes into the folder of a game that is closed.
        let _ = self.done.recv();
    }
}

/// The files of a level, read except for the values.
pub(crate) struct LevelFile {
    index_text: Vec<u8>,
    /// Empty between two starts of a play: that of a large level takes hundreds of megabytes.
    index: RefCell<Json>,
    scene_text: Place,
    values: Arc<ValuesFile>,
}

impl LevelFile {
    /// `None` when there is none, or when it is of another state of the game.
    pub fn open(
        files: &FileSystem,
        folder: &str,
        forms: ParkedFiles,
        stamp: impl FnOnce() -> LevelStamp,
    ) -> Option<Self> {
        let path = format!("{folder}{INDEX_NAME}");
        if !files.exists(&path) {
            return None;
        }
        let open = || -> Result<Option<Self>> {
            let index_text = files.read(&path)?;
            let index = Json::parse(&index_text)?;
            // Nothing changes in a package.
            let is_in_package = files.find_loose_file(&path).is_none();
            if !is_in_package && index.str_or("stamp", "") != stamp().to_text() {
                return Ok(None);
            }
            let file = files.open_file(&format!("{folder}{}", index.str_or("file", "")))?;
            let values = Arc::new(ValuesFile { file, forms });
            Ok(Some(Self {
                scene_text: Place::read(&index["scene_text"])?,
                index_text,
                index: RefCell::new(index),
                values,
            }))
        };
        let opened = open().context(path.clone());
        opened.unwrap_or_else(|error| {
            warn!("The level is read as a whole: {}", error.message);
            None
        })
    }

    pub fn index(&self) -> Ref<'_, Json> {
        if self.index.borrow().is_null() {
            // It was read when the file was opened.
            let index = Json::parse(&self.index_text);
            self.index.replace(index.unwrap_or_default());
        }
        self.index.borrow()
    }
    pub fn forget_index(&self) {
        self.index.replace(Json::Null);
    }

    /// The scene as one document.
    pub fn read_scene_text(&self) -> Result<String> {
        let place = &self.scene_text;
        let text = self
            .values
            .file
            .read_at(place.offset_bytes, place.size_bytes)?;
        String::from_utf8(text)
            .map_err(|error| Error::invalid(format!("the scene text is broken: {error}")))
    }

    /// Of all units, and at the end of what is always there. `entities` are all, in the order of the index.
    pub fn list_units(&self, entities: &[(EntityId, Uuid)]) -> Result<Vec<Arc<UnitFile>>> {
        let index = self.index();
        let units = index["values"].elements().iter();
        units.map(|unit| self.unit(unit, entities)).collect()
    }
    pub fn always_there(&self, entities: &[(EntityId, Uuid)]) -> Result<Arc<UnitFile>> {
        let index = self.index();
        let units = index["values"].elements();
        let always = units.last();
        self.unit(always.unwrap_or(&Json::Null), entities)
    }

    fn unit(&self, json: &Json, entities: &[(EntityId, Uuid)]) -> Result<Arc<UnitFile>> {
        let of_unit = json["entities"].elements().iter();
        let of_unit = of_unit.map(|place| entities.get(place.as_usize()?).copied());
        let of_unit: Option<Vec<_>> = of_unit.collect();
        Ok(Arc::new(UnitFile {
            values: self.values.clone(),
            place: Place::read(&json["values"])?,
            entities: of_unit.ok_or_else(|| Error::invalid("a unit names nobody"))?,
            components: json["components"].texts().map(str::to_owned).collect(),
            read: Mutex::default(),
            is_broken: AtomicBool::new(false),
        }))
    }
}
