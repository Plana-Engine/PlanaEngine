//! A list of rows: sections of fields under headers that open and close.

use std::collections::{BTreeSet, HashMap};
use std::ops::Range;

use plana_asset::humanoid::BoneId;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, TypeInfo};
use plana_core::string_id::StringId;
use plana_ui::resources::UiRequestedAction;

use crate::fields::value::{FieldOwner, FieldValue};
use crate::fields::{EditorFieldItem, row_file};
use crate::input_keys::KeyRow;
use crate::names::{matches_search, space_words};

const ADVANCED: &str = "Advanced";

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Level {
    Section,
    Group,
    /// Over a group's own advanced fields.
    Subgroup,
}

/// What a button row does to its owner.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FieldButton {
    Save,
    Reset,
    Add,
    Play,
    Record,
}

/// What a row stands for.
#[derive(Clone)]
pub enum RowSource {
    /// A click on it shows or hides the rows under it.
    Opener {
        level: Level,
        /// Its name in `Sections`.
        section: String,
        /// What its close button takes away.
        removes: Option<FieldOwner>,
    },
    Value(FieldValue),
    Button {
        owner: FieldOwner,
        button: FieldButton,
    },
    /// The keys of an input action.
    Keys(KeyRow),
    /// Which joint of a character is this bone.
    Bone(BoneId),
    /// Text over the rows below it.
    Heading,
}

pub struct FieldRow {
    pub source: RowSource,
    pub item: EditorFieldItem,
}

/// Which rows are open. Sections start open and most groups closed; a click on the row flips one.
#[derive(Clone, Copy)]
pub struct Sections<'a> {
    pub flipped: &'a BTreeSet<String>,
    /// A search is typed, and reaches every field.
    pub shows_all: bool,
}

/// What a section shows.
pub struct Section<'a> {
    /// In `Sections`.
    pub name: &'a str,
    pub label: String,
    pub owner: FieldOwner,
    /// Where the fields are inside the owner's JSON.
    pub path: &'a [String],
    /// The header has a button that takes the component off the entity.
    pub is_removable: bool,
}

/// The rows of a list while they are put together.
pub struct FieldRows<'a> {
    sections: Sections<'a>,
    rows: Vec<FieldRow>,
}

/// The rows of a list as they show, by their place in it.
#[derive(Clone, Default)]
pub struct ShownRows(pub(crate) Vec<RowSource>);

/// Only what a file keeps gets a row: anything else is what the running game computes.
pub(crate) fn is_shown(field: &FieldInfo) -> bool {
    field.passes(FieldFilter::InFile)
}

/// The closable row that the field stands under. A plain advanced field joins the section's Advanced row, where a group
/// of that name also is.
fn row_group(field: &FieldInfo) -> Option<&'static str> {
    let group = field.key.split_once('.').map(|(group, _)| group);
    group.or(field.flags.advanced.then_some(ADVANCED))
}

impl<'a> FieldRows<'a> {
    pub fn new(sections: Sections<'a>) -> Self {
        Self {
            sections,
            rows: Vec::new(),
        }
    }
    pub fn len(&self) -> usize {
        self.rows.len()
    }
    pub fn is_empty(&self) -> bool {
        self.rows.is_empty()
    }
    /// The rows from this place on, to say more in them.
    pub fn since(&mut self, first: usize) -> &mut [FieldRow] {
        &mut self.rows[first..]
    }

    /// Adds a row that opens and closes, and returns whether the rows under it are to follow.
    pub fn add_opener(&mut self, level: Level, name: String, label: String) -> bool {
        self.add_opener_with(level, name, label, level == Level::Section)
    }
    pub fn add_group(&mut self, name: String, label: String, starts_open: bool) -> bool {
        self.add_opener_with(Level::Group, name, label, starts_open)
    }
    fn add_opener_with(
        &mut self,
        level: Level,
        name: String,
        label: String,
        starts_open: bool,
    ) -> bool {
        let is_flipped = self.sections.flipped.contains(&name);
        let is_open = self.sections.shows_all || starts_open != is_flipped;
        let template = match level {
            Level::Section => "header",
            Level::Group => "group",
            Level::Subgroup => "subgroup",
        };
        let arrow = if is_open {
            "editor.icon.open"
        } else {
            "editor.icon.closed"
        };
        self.rows.push(FieldRow {
            source: RowSource::Opener {
                level,
                section: name,
                removes: None,
            },
            item: EditorFieldItem {
                template: row_file(template),
                label,
                value: arrow.to_owned(),
                ..EditorFieldItem::default()
            },
        });
        is_open
    }

    /// Gives the opener that was just added a button that takes this away.
    pub fn offer_removal(&mut self, owner: FieldOwner) {
        if let Some(opener) = self.rows.last_mut()
            && let RowSource::Opener { removes, .. } = &mut opener.source
        {
            *removes = Some(owner);
            opener.item.checked = true;
        }
    }

    /// Adds the section's header, and under it a row for each field: the plain ones, then the "Group.Field" ones under a
    /// row for each group unless all are in one. Advanced fields come last, under an Advanced row of the section or of
    /// their group.
    /// Returns whether the section is open.
    pub fn add_section(
        &mut self,
        section: &Section,
        info: &'static TypeInfo,
        values: &Json,
    ) -> bool {
        let label = section.label.clone();
        let is_open = self.add_opener(Level::Section, section.name.to_owned(), label);
        if section.is_removable {
            self.offer_removal(section.owner.clone());
        }
        if !is_open {
            return false;
        }
        let mut groups = Vec::new();
        for field in info.fields.iter().filter(|field| is_shown(field)) {
            let group = row_group(field);
            if !groups.contains(&group) {
                groups.push(group);
            }
        }
        if let [group] = groups[..] {
            self.add_group_fields(section, info, values, group);
            return true;
        }
        self.add_group_fields(section, info, values, None);
        groups.sort_by_key(|group| *group == Some(ADVANCED));
        for group in groups.into_iter().flatten() {
            let name = format!("{}/{group}", section.name);
            if self.add_opener(Level::Group, name, space_words(group)) {
                self.add_group_fields(section, info, values, Some(group));
            }
        }
        true
    }

    fn add_group_fields(
        &mut self,
        section: &Section,
        info: &'static TypeInfo,
        values: &Json,
        group: Option<&str>,
    ) {
        let of_group = info
            .fields
            .iter()
            .filter(|field| is_shown(field) && row_group(field) == group);
        let (advanced, usual): (Vec<_>, Vec<_>) =
            of_group.partition(|field| group != Some(ADVANCED) && field.flags.advanced);
        for field in usual {
            self.add_field(section, field, values);
        }
        if advanced.is_empty() {
            return;
        }
        let name = format!("{}/{}/{ADVANCED}", section.name, group.unwrap_or_default());
        if self.add_opener(Level::Subgroup, name, ADVANCED.to_owned()) {
            for field in advanced {
                self.add_field(section, field, values);
            }
        }
    }
    pub fn add_field(&mut self, section: &Section, field: &'static FieldInfo, values: &Json) {
        let owner = section.owner.clone();
        self.add_value(FieldValue::read(owner, section.path, field, values));
    }
    pub fn add_value(&mut self, value: FieldValue) {
        self.rows.push(FieldRow {
            item: value.describe(),
            source: RowSource::Value(value),
        });
    }
    pub(crate) fn last_item(&mut self) -> Option<&mut EditorFieldItem> {
        self.rows.last_mut().map(|row| &mut row.item)
    }
    pub(crate) fn add_row(&mut self, source: RowSource, item: EditorFieldItem) {
        self.rows.push(FieldRow { source, item });
    }
    pub fn add_button(&mut self, owner: FieldOwner, button: FieldButton, label: String) {
        self.rows.push(FieldRow {
            source: RowSource::Button { owner, button },
            item: EditorFieldItem {
                template: row_file("button"),
                label,
                ..EditorFieldItem::default()
            },
        });
    }

    /// The rows that match the search. An opener that matches keeps all its rows; any other keeps the matching ones, and
    /// itself only when one is left.
    pub fn finish(self, search: &str) -> Vec<FieldRow> {
        let mut rows = if search.is_empty() {
            self.rows
        } else {
            keep_matching(self.rows, search)
        };
        let mut uses: HashMap<String, u32> = HashMap::new();
        for row in &mut rows {
            let mut key = row.source.key();
            // Two headings of one owner can still be alike.
            let before = uses.entry(key.clone()).or_default();
            if *before > 0 {
                key = format!("{key}|#{before}");
            }
            *before += 1;
            row.item.key = key;
        }
        rows
    }
}

impl FieldOwner {
    fn key(&self) -> String {
        match self {
            Self::Component { entity, name } => format!("{entity}|{name}"),
            Self::Tuning(name) => (*name).to_owned(),
            Self::Material(path) => path.clone(),
            Self::EffectPart { effect, path } => format!("{effect}|{}", path.join("|")),
        }
    }
}

impl RowSource {
    /// Names the row across frames.
    fn key(&self) -> String {
        match self {
            Self::Opener { level, section, .. } => format!("{level:?}|{section}"),
            Self::Value(value) => format!("{}|{}", value.owner.key(), value.path.join("|")),
            Self::Button { owner, button } => format!("{button:?}|{}", owner.key()),
            Self::Keys(keys) => format!("{}|{}", KeyRow::OWNER, keys.path.join("|")),
            Self::Bone(bone) => format!("Bone|{}", bone.vrm_name()),
            Self::Heading => "Heading".to_owned(),
        }
    }
}

fn keep_matching(rows: Vec<FieldRow>, search: &str) -> Vec<FieldRow> {
    /// An opener above the row at hand.
    struct Above {
        level: Level,
        matches: bool,
        /// Until the first row under it is kept.
        row: Option<FieldRow>,
    }
    let mut above: Vec<Above> = Vec::new();
    let mut kept: Vec<FieldRow> = Vec::new();
    for row in rows {
        let is_found =
            |name: &str| matches_search(name, search) || matches_search(&space_words(name), search);
        let item = &row.item;
        // A field is also found by its full name, "Group.Field", and a section by its component's name.
        let matches = matches_search(&item.label, search)
            || matches_search(&item.note, search)
            || match &row.source {
                RowSource::Opener { level, section, .. } => {
                    *level == Level::Section
                        && is_found(section.rsplit('/').next().unwrap_or(section))
                }
                RowSource::Value(value) => is_found(value.field.key),
                RowSource::Button { owner, .. } => match kept.last().map(|row| &row.source) {
                    Some(RowSource::Value(value)) => value.owner == *owner,
                    Some(RowSource::Button { owner: before, .. }) => before == owner,
                    _ => false,
                },
                RowSource::Keys(_) | RowSource::Bone(_) | RowSource::Heading => false,
            };
        let is_under_match = |above: &[Above]| above.iter().any(|above| above.matches);
        if let RowSource::Opener { level, .. } = row.source {
            above.retain(|above| above.level < level);
            above.push(Above {
                level,
                matches,
                row: Some(row),
            });
            if is_under_match(&above) {
                kept.extend(above.iter_mut().filter_map(|above| above.row.take()));
            }
        } else if matches || is_under_match(&above) {
            kept.extend(above.iter_mut().filter_map(|above| above.row.take()));
            kept.push(row);
        }
    }
    kept
}

impl FieldRow {
    /// Offers the way back to what the field starts from; `start_values` is the JSON of its owner before anyone changed
    /// it.
    pub fn offer_reset(&mut self, start_values: &Json) {
        if let RowSource::Value(value) = &mut self.source
            && let [key] = &value.path[..]
        {
            let start = start_values.get(key);
            if *start != value.held() {
                value.start = Some(start.clone());
                self.item.can_reset = true;
            }
        }
    }
    pub fn mark_unsaved(&mut self, mark: &str, tip: String) {
        self.item.label.push_str(mark);
        self.item.label_style = StringId::new("editor_question");
        self.item.tip = tip;
    }
}

impl ShownRows {
    pub(crate) const NONE: Self = Self(Vec::new());
    pub fn find(&self, asked: &UiRequestedAction) -> Option<&RowSource> {
        self.0.get(asked.item()?)
    }
    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }
    pub fn iter(&self) -> impl Iterator<Item = &RowSource> {
        self.0.iter()
    }
    pub fn find_value(&self, wanted: &FieldValue) -> Option<(usize, &FieldValue)> {
        let mut rows = self.0.iter().enumerate();
        rows.find_map(|(place, row)| match row {
            RowSource::Value(value) if value.is_same_field(wanted) => Some((place, value)),
            _ => None,
        })
    }
    pub fn place_of_section(&self, name: &str) -> Option<usize> {
        self.0.iter().position(|row| {
            matches!(row, RowSource::Opener { level: Level::Section, section, .. } if section == name)
        })
    }
    /// The pixels from the top of the list to the bottom of this many rows from `place` on.
    pub fn pixels_of(place: usize, count: usize) -> Range<f32> {
        /// The height of the files under engine://editor/ui/field_rows/.
        const ROW_PIXELS: f32 = 24.0;
        place as f32 * ROW_PIXELS..(place + count) as f32 * ROW_PIXELS
    }
}
