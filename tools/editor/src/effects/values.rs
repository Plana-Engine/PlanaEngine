//! What the values of an effect hold in its file, and what their rows show of them.

use std::sync::LazyLock;

use plana_core::json::Json;
use plana_core::math::Vec4;
use plana_core::reflect::{FieldInfo, FieldKind};
use plana_particles::effect::RenderKind;
use plana_particles::sections::{self, Section, SectionKind};
use plana_particles::values::{ParticleValue as _, RANDOM};

use crate::fields::{FieldValue, ValueShape};

pub(super) struct EffectField {
    /// Of one number or color, also when particles differ in it or it changes over their life.
    pub info: FieldInfo,
    pub shape: ValueShape,
    pub is_texture: bool,
}

pub(super) struct EffectSection {
    pub section: &'static Section,
    pub fields: Vec<EffectField>,
}

static SECTIONS: LazyLock<Vec<EffectSection>> = LazyLock::new(|| {
    let sections = sections::list().iter();
    sections.map(describe_section).collect()
});

fn describe_section(section: &'static Section) -> EffectSection {
    let schema = section.info.json_schema();
    let mut fields = Vec::new();
    if section.kind == SectionKind::Render {
        let mut info = FieldInfo::of::<RenderKind>("Type");
        info.description = "What each particle is drawn as";
        fields.push(EffectField {
            info,
            shape: ValueShape::Plain,
            is_texture: false,
        });
    }
    fields.extend(section.info.fields.iter().map(|field| {
        let mut info = field.clone();
        let mut shape = ValueShape::Plain;
        for written in schema
            .get("properties")
            .get(field.key)
            .get("anyOf")
            .elements()
        {
            let object = written.get("properties");
            if object.contains(RANDOM) {
                shape = ValueShape::Range;
            } else if object.contains(life_key(field)) {
                shape = ValueShape::LifeKeys;
            }
        }
        if shape != ValueShape::Plain {
            info.kind = field.element_kind;
        }
        let is_path = field.kind == FieldKind::String;
        EffectField {
            is_texture: is_path && (field.key.ends_with("Texture") || field.key == "AlphaMask"),
            info,
            shape,
        }
    }));
    EffectSection { section, fields }
}

/// What the object at that place of the effect may hold. `path` is as in `FieldOwner::EffectPart`.
pub(super) fn find_section(path: &[String], values: &Json) -> Option<&'static EffectSection> {
    let path: Vec<&str> = path.iter().map(String::as_str).collect();
    let (kind, name) = match path[..] {
        ["Emitters", _] => (SectionKind::Emitter, "Emitter"),
        ["Emitters", _, "Spawn"] => (SectionKind::Spawn, "Spawn"),
        ["Emitters", _, "Init", module] => (SectionKind::Init, module),
        ["Emitters", _, "Update", module] => (SectionKind::Update, module),
        ["Emitters", _, "Render"] => (SectionKind::Render, values.str_or("Type", "")),
        ["Emitters", _, "Render", option] => (SectionKind::RenderOption, option),
        _ => return None,
    };
    let is_wanted =
        |known: &&EffectSection| known.section.kind == kind && known.section.info.name == name;
    SECTIONS.iter().find(is_wanted)
}

fn life_key(field: &FieldInfo) -> &'static str {
    if field.flags.linear_color {
        Vec4::OVER_LIFE
    } else {
        f32::OVER_LIFE
    }
}

/// A single value is both ends.
fn read_ends(written: &Json) -> Json {
    let ends = written.find(RANDOM).cloned();
    ends.unwrap_or_else(|| Json::Array(vec![written.clone(), written.clone()]))
}

/// What a row of this shape shows of a value as the file has it.
pub(super) fn read_shown(field: &FieldInfo, shape: ValueShape, written: &Json) -> Json {
    match shape {
        ValueShape::Plain => written.clone(),
        ValueShape::Range => read_ends(written),
        ValueShape::RangeEnd(end) => read_ends(written).at(end).clone(),
        ValueShape::LifeKeys => {
            let keys = written.find(life_key(field)).cloned();
            // A single value is one key at birth.
            let only = || Json::Array(vec![0.0.into(), written.clone()]);
            keys.unwrap_or_else(|| Json::Array(vec![only()]))
        }
    }
}

/// The value as the file has it once its row shows `shown`; it is `written` before. Null takes it away.
pub(super) fn write_shown(value: &FieldValue, shown: &Json, written: &Json) -> Json {
    let named = |key, list| {
        let mut object = Json::object();
        object.set(key, list);
        object
    };
    let write_ends = |ends: Json| {
        if ends.at(0) == ends.at(1) {
            ends.at(0).clone()
        } else {
            named(RANDOM, ends)
        }
    };
    match (value.shape, shown.elements()) {
        (ValueShape::Plain, _) if shown.as_str() == Some("") => Json::Null,
        (ValueShape::Plain, _) => shown.clone(),
        (ValueShape::Range, _) => write_ends(shown.clone()),
        (ValueShape::RangeEnd(end), _) => {
            let mut ends = read_ends(written);
            *ends.at_mut(end) = shown.clone();
            write_ends(ends)
        }
        (ValueShape::LifeKeys, [only]) => only.at(1).clone(),
        (ValueShape::LifeKeys, _) => named(life_key(value.field), shown.clone()),
    }
}
