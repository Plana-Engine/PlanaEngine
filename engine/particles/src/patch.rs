//! Editing an effect by the names of its emitters and modules.

use plana_core::engine_assets::DEFAULT_PARTICLE_TEXTURE;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::reflect::NamedEnum;
use plana_core::{bail, json_object};

use crate::effect::{Effect, RenderKind};
use crate::sections::{self, SectionKind};

const MODULE_LISTS: [(&str, SectionKind); 2] =
    [("init", SectionKind::Init), ("update", SectionKind::Update)];

/// In the patch of a new emitter: the name of the one it starts as a copy of.
const COPY_OF: &str = "copy_of";

const SEEN_AT_NIGHT_NITS: f64 = 1000.0;

/// An effect file's JSON with its lists keyed by name: emitters by name, "Init" and "Update" modules by type. A patch
/// has this shape too, so what is read can be sent back with one value changed.
pub fn to_keyed(root: &Json) -> Json {
    let mut emitters = Json::object();
    let mut names = Vec::new();
    for emitter in root["emitters"].elements() {
        let name = emitter.str_or("name", "");
        let mut entry = emitter.clone();
        entry.remove("name");
        for (key, _) in MODULE_LISTS {
            let mut modules = Json::object();
            for module in emitter[key].elements() {
                let mut values = module.clone();
                values.remove("type");
                modules.set(module.str_or("type", ""), values);
            }
            if modules.is_empty() {
                entry.remove(key);
            } else {
                entry.set(key, modules);
            }
        }
        emitters.set(name, entry);
        names.push(name);
    }
    let mut keyed = root.clone();
    keyed.remove("schema_version");
    keyed.set("emitters", emitters);
    keyed.set("emitter_order", names);
    keyed
}

/// The effect JSON with a keyed patch put in. A given value replaces the old one whole, null takes an emitter, a
/// module, a render option or a value away, and a name that is not there yet is added with its starting values. The
/// result still has to go through `Effect::parse`.
pub fn patch(root: &Json, patch: &Json) -> Result<Json> {
    check_object(patch, "the patch")?;
    let mut patched = root.clone();
    for (key, value) in patch.members() {
        if key == "emitters" {
            patch_emitters(&mut patched, value)?;
        } else {
            set_or_erase(&mut patched, key, value);
        }
    }
    Ok(patched)
}

/// `now` without the edit that turned `before` into `after`: each value it changed is back as in `before`, the rest
/// stays. The result still has to go through `Effect::parse`.
pub fn revert(before: &Json, after: &Json, now: &Json) -> Json {
    if after == now {
        return before.clone();
    }
    if before == after {
        return now.clone();
    }
    let sides = [before, after, now];
    if sides.iter().all(|side| side.is_object()) {
        let mut reverted = Json::object();
        for key in before.members().keys().chain(now.members().keys()) {
            let kept = revert(&before[key], &after[key], &now[key]);
            if !kept.is_null() {
                reverted.set(key, kept);
            }
        }
        return reverted;
    }
    if sides.iter().all(|side| is_named_list(side)) {
        let mut reverted = Vec::new();
        for element in before.elements().iter().chain(now.elements()) {
            let name = name_in_list(element);
            if reverted.iter().any(|kept| name_in_list(kept) == name) {
                continue;
            }
            let [before, after, now] = sides.map(|side| find_in_list(side, name));
            let kept = revert(before, after, now);
            if !kept.is_null() {
                reverted.push(kept);
            }
        }
        return if reverted.is_empty() {
            Json::Null
        } else {
            Json::Array(reverted)
        };
    }
    before.clone()
}

/// An emitter's name or a module's type; empty for anything else in a list, such as a curve's key.
fn name_in_list(element: &Json) -> &str {
    element.str_or("name", element.str_or("type", ""))
}
fn is_named_list(list: &Json) -> bool {
    let has_name = |element| !name_in_list(element).is_empty();
    list.is_null() || (list.is_array() && list.elements().iter().all(has_name))
}
fn find_in_list<'a>(list: &'a Json, name: &str) -> &'a Json {
    let found = list
        .elements()
        .iter()
        .find(|element| name_in_list(element) == name);
    found.unwrap_or(&Json::Null)
}

fn check_object(patch: &Json, what: &str) -> Result<()> {
    if !patch.is_object() {
        bail!("{what} must be an object");
    }
    Ok(())
}
fn not_found(message: String) -> Error {
    Error::new(ErrorCode::NotFound, message)
}

fn starting_values(kind: SectionKind, name: &str) -> Json {
    sections::find(kind, name).map_or_else(Json::object, |section| section.starts_with.clone())
}
fn starting_module(kind: SectionKind, name: &str) -> Json {
    let mut module = starting_values(kind, name);
    module.set("type", name);
    module
}

fn set_or_erase(target: &mut Json, key: &str, value: &Json) {
    if value.is_null() {
        target.remove(key);
    } else {
        target.set(key, value.clone());
    }
}
fn patch_values(target: &mut Json, patch: &Json) {
    for (key, value) in patch.members() {
        set_or_erase(target, key, value);
    }
}

/// The list at that key, made when it is not there.
fn list_at<'a>(object: &'a mut Json, key: &str) -> &'a mut Vec<Json> {
    let entry = &mut object[key];
    if !entry.is_array() {
        *entry = Json::array();
    }
    match entry {
        Json::Array(list) => list,
        _ => unreachable!("it was just made one"),
    }
}
fn position(list: &[Json], key: &str, name: &str) -> Option<usize> {
    list.iter()
        .position(|element| element.str_or(key, "") == name)
}

fn patch_emitters(root: &mut Json, patch: &Json) -> Result<()> {
    check_object(patch, "'emitters' (emitters by name)")?;
    for (name, change) in patch.members() {
        let emitters = list_at(root, "emitters");
        let known = position(emitters, "name", name);
        if change.is_null() {
            let index = known.ok_or_else(|| not_found(format!("no emitter '{name}'")))?;
            emitters.remove(index);
            continue;
        }
        check_object(change, &format!("emitter '{name}'"))?;
        let index = if let Some(index) = known {
            index
        } else {
            let started = start_emitter(root, name, change)?;
            let emitters = list_at(root, "emitters");
            emitters.push(started);
            emitters.len() - 1
        };
        let emitter = &mut list_at(root, "emitters")[index];
        patch_emitter(emitter, change)
            .map_err(|error| error.context(format!("emitter '{name}'")))?;
    }
    Ok(())
}

fn start_emitter(root: &Json, name: &str, patch: &Json) -> Result<Json> {
    let copied = patch.str_or(COPY_OF, "");
    if copied.is_empty() {
        let glows = Effect::parse(root, "").is_ok_and(|effect| effect.gives_light());
        return Ok(make_emitter(name, glows));
    }
    let emitters = root["emitters"].elements();
    let index = position(emitters, "name", copied)
        .ok_or_else(|| not_found(format!("no emitter '{copied}' to copy")))?;
    let mut copy = emitters[index].clone();
    copy.set("name", name);
    Ok(copy)
}

fn make_emitter(name: &str, glows: bool) -> Json {
    let modules =
        ["Lifetime", "ConeVelocity", "Size"].map(|name| starting_module(SectionKind::Init, name));
    let mut render = json_object! { "type": "Sprite", "texture": DEFAULT_PARTICLE_TEXTURE };
    if glows {
        render.set("emissive_nits", SEEN_AT_NIGHT_NITS);
    }
    json_object! {
        "name": name,
        "max_particles": 256,
        "spawn": json_object! { "rate_per_sec": 30.0 },
        "init": modules.to_vec(),
        "render": render,
    }
}

fn patch_emitter(emitter: &mut Json, patch: &Json) -> Result<()> {
    if let Some(render) = patch.get("render") {
        patch_render(emitter, render)?;
    }
    for (key, kind) in MODULE_LISTS {
        if let Some(modules) = patch.get(key) {
            patch_modules(emitter, key, kind, modules)?;
        }
    }
    for (key, value) in patch.members() {
        match key.as_str() {
            "render" | "init" | "update" | COPY_OF => {}
            "spawn" if value.is_object() => patch_values(emitter.entry_object("spawn"), value),
            _ => set_or_erase(emitter, key, value),
        }
    }
    Ok(())
}

fn patch_modules(emitter: &mut Json, key: &str, kind: SectionKind, patch: &Json) -> Result<()> {
    check_object(patch, &format!("'{key}' (modules by type)"))?;
    let modules = list_at(emitter, key);
    for (name, change) in patch.members() {
        let known = position(modules, "type", name);
        if change.is_null() {
            let index = known.ok_or_else(|| not_found(format!("no '{name}' module in '{key}'")))?;
            modules.remove(index);
            continue;
        }
        check_object(change, &format!("module '{name}'"))?;
        let index = known.unwrap_or_else(|| {
            modules.push(starting_module(kind, name));
            modules.len() - 1
        });
        patch_values(&mut modules[index], change);
    }
    if modules.is_empty() {
        emitter.remove(key);
    }
    Ok(())
}

fn patch_render(emitter: &mut Json, patch: &Json) -> Result<()> {
    check_object(patch, "'render'")?;
    let wanted = patch.str_or("type", "");
    if let Some(kind) = RenderKind::from_name(wanted)
        && emitter["render"].str_or("type", "") != wanted
    {
        switch_renderer(emitter, kind);
    }
    let render = emitter.entry_object("render");
    for (key, value) in patch.members() {
        let option = sections::find(SectionKind::RenderOption, key);
        if let Some(option) = option.filter(|_| value.is_object()) {
            if !render.contains(key) {
                render.set(key, option.starts_with.clone());
            }
            patch_values(render.entry_object(key), value);
        } else {
            set_or_erase(render, key, value);
        }
    }
    Ok(())
}

/// Takes away what the new renderer cannot have, so changing only the type is enough.
fn switch_renderer(emitter: &mut Json, kind: RenderKind) {
    let render = emitter.entry_object("render");
    let mut kept = starting_values(SectionKind::Render, kind.name());
    for (key, value) in render.members() {
        if sections::renderers_with_key(key).contains(&kind) {
            kept.set(key, value.clone());
        }
    }
    kept.set("type", kind.name());
    *render = kept;
    for (key, list) in MODULE_LISTS {
        if let Some(Json::Array(modules)) = emitter.get_mut(key) {
            modules.retain(|module| {
                sections::find(list, module.str_or("type", ""))
                    .is_none_or(|section| section.applies_to(kind))
            });
        }
    }
}
