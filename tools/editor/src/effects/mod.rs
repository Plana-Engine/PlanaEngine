//! The particle effect that is open by itself. Every edit is a `particle_patch`, as an agent sends it.

mod rows;
mod values;

use std::collections::BTreeSet;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::NamedEnum as _;
use plana_particles::patch::to_keyed;
use plana_particles::sections::{self, SectionKind};
use plana_platform::file_system::FileSystem;

use crate::context::EditorContext;
use crate::dialogs::{DialogChoice, Picker};
use crate::fields::{FieldButton, FieldRow, FieldValue};
use crate::shortcuts::ShortcutCommand;

const EFFECT_RECORDING_SEC: u32 = 3;

pub struct OpenEffect {
    pub path: String,
    /// Why the file cannot be read now; the values are the last ones that could.
    pub problem: Option<String>,
    /// As `to_keyed` gives it.
    root: Json,
    pub is_unsaved: bool,
    pub hidden_emitters: Vec<String>,
    /// Details shows only this one.
    pub selected_emitter: Option<String>,
    /// What a texture value offers.
    textures: Arc<[String]>,
    next_look_sec: f64,
}

fn list_textures(assets: &AssetManager, files: &FileSystem) -> Arc<[String]> {
    let folders = ["game://particles/textures", "engine://particles/textures"];
    let sources = assets.list_sources();
    let textures = folders.into_iter().flat_map(|folder| {
        let mut textures = BTreeSet::from_iter(files.list_files(folder, ".png", true));
        let is_inside =
            |path: &&String| path.starts_with(&format!("{folder}/")) && path.ends_with(".png");
        textures.extend(sources.iter().filter(is_inside).cloned());
        textures
    });
    textures.collect()
}

/// The patch that puts `value` at this place. Null takes away what is there.
fn patch_at(path: &[String], value: Json) -> Json {
    path.iter().rev().fold(value, |inside, key| {
        let mut outside = Json::object();
        outside.set(key, inside);
        outside
    })
}

/// What emitters had that their new renderers cannot take.
fn list_lost_with_renderer(before: &Json, now: &Json) -> Vec<String> {
    let mut lost = Vec::new();
    for (name, had) in before.members() {
        let has = &now[name];
        let renderer = |emitter: &Json| emitter["Render"]["Type"].clone();
        if has.is_null() || renderer(had) == renderer(has) {
            continue;
        }
        for list in ["Render", "Init", "Update"] {
            let names = had[list].members().keys();
            lost.extend(names.filter(|name| !has[list].contains(name)).cloned());
        }
    }
    lost
}

impl OpenEffect {
    fn new(path: &str) -> Self {
        Self {
            path: path.to_owned(),
            problem: None,
            root: Json::Null,
            is_unsaved: false,
            hidden_emitters: Vec::new(),
            selected_emitter: None,
            textures: Arc::default(),
            next_look_sec: 0.0,
        }
    }

    pub fn emitter_names(&self) -> impl Iterator<Item = &str> {
        let names = self.root["EmitterOrder"].elements().iter();
        names.filter_map(Json::as_str)
    }
    fn emitter(&self, name: &str) -> &Json {
        &self.root["Emitters"][name]
    }
    fn shown_emitters(&self) -> Vec<String> {
        let names = self.emitter_names().map(str::to_owned);
        names
            .filter(|name| !self.hidden_emitters.contains(name))
            .collect()
    }

    /// The object at that place with the values that its file leaves out; `None` when it is gone.
    pub(crate) fn read_part(&self, path: &[String]) -> Option<Json> {
        let written = path.iter().fold(&self.root, |object, key| &object[key]);
        // An effect without a "Spawn" has its values all the same.
        let is_spawn = path.len() == 3 && path[2] == "Spawn";
        if written.is_null() && !is_spawn {
            return None;
        }
        let section = values::find_section(path, written);
        let mut whole = section.map_or_else(Json::object, |known| known.section.defaults.clone());
        for (key, value) in written.members() {
            whole.set(key, value.clone());
        }
        Some(whole)
    }

    /// A free name for a new emitter, or for a copy of one: "smoke_3" beside "smoke" and "smoke_2".
    fn name_new_emitter(&self, copy_of: Option<&str>) -> String {
        let is_number = |letter: char| letter == '_' || letter.is_ascii_digit();
        let base = copy_of.map_or("emitter", |copied| copied.trim_end_matches(is_number));
        let is_taken = |name: &String| self.root["Emitters"].contains(name);
        let numbered = (2..).map(|number| format!("{base}_{number}"));
        let mut names = std::iter::once(base.to_owned()).chain(numbered);
        names
            .find(|name| !name.is_empty() && !is_taken(name))
            .expect("some number is free")
    }

    /// What the emitter does not have and its renderer can take: the section, its place and its translated kind's key.
    fn list_missing_parts(
        &self,
        emitter: &str,
    ) -> Vec<(&'static sections::Section, Vec<String>, &'static str)> {
        let has = self.emitter(emitter);
        let renderer = has["Render"].str_or("Type", "");
        let mut missing = Vec::new();
        for section in sections::list() {
            let (list, kind) = match section.kind {
                SectionKind::Init => ("Init", "editor.effect.at_birth"),
                SectionKind::Update => ("Update", "editor.effect.over_life"),
                SectionKind::RenderOption => ("Render", "editor.effect.render"),
                _ => continue,
            };
            let can_have = section.renderers.iter().any(|kind| kind.name() == renderer);
            let name = section.info.name;
            if can_have && !has[list].contains(name) {
                missing.push((
                    section,
                    rows::part(&["Emitters", emitter, list, name]),
                    kind,
                ));
            }
        }
        missing.sort_by_key(|(section, ..)| section.info.name);
        missing
    }
}

impl EditorContext<'_> {
    pub(crate) fn selected_emitter(&self) -> Option<&str> {
        self.effect.as_ref()?.selected_emitter.as_deref()
    }

    /// In every frame, and after an edit.
    pub(crate) fn read_open_effect(&mut self) {
        let runtime = self.commands.runtime();
        let Some(path) = runtime.find_open_effect() else {
            *self.effect = None;
            return;
        };
        let known = self.effect.take().filter(|effect| effect.path == path);
        let effect = self
            .effect
            .insert(known.unwrap_or_else(|| OpenEffect::new(path)));
        match runtime.read_effect(path) {
            Ok(read) => {
                effect.problem = None;
                effect.root = to_keyed(&read.root);
                effect.is_unsaved = read.is_unsaved;
                effect.hidden_emitters = read.hidden_emitters;
            }
            Err(error) => effect.problem = Some(error.message),
        }
        if effect.next_look_sec <= self.desk.now_sec {
            const LOOK_INTERVAL_SEC: f64 = 2.0;
            effect.next_look_sec = self.desk.now_sec + LOOK_INTERVAL_SEC;
            effect.textures = list_textures(runtime.assets(), runtime.files());
        }
        let emitters = &effect.root["Emitters"];
        if effect
            .selected_emitter
            .as_ref()
            .is_some_and(|name| !emitters.contains(name))
        {
            effect.selected_emitter = None;
        }
    }

    pub(crate) fn list_effect_rows(&self, search: &str) -> Vec<FieldRow> {
        let effect = self.effect.as_ref();
        let effect = effect.filter(|effect| effect.problem.is_none());
        effect.map_or_else(Vec::new, |effect| {
            rows::list_effect_rows(self, effect, search)
        })
    }

    fn patch_effect(&mut self, patch: Json) -> Result<()> {
        let Some(effect) = &self.effect else {
            return Ok(());
        };
        let before = effect.root["Emitters"].clone();
        let params = json_object! { "Path": effect.path.as_str(), "Patch": patch };
        self.invoke("particle_patch", &params)?;
        self.read_open_effect();
        let now = self.effect.as_ref().map(|effect| &effect.root["Emitters"]);
        let lost = now.map_or_else(Vec::new, |now| list_lost_with_renderer(&before, now));
        if !lost.is_empty() {
            let values = [
                ("names", lost.join(", ").into()),
                ("keys", self.describe_key(ShortcutCommand::Undo).into()),
            ];
            self.say_with("editor.effect.lost_with_renderer", values);
        }
        Ok(())
    }

    /// For a caller that needs no answer. Returns whether it worked. If not, the status bar says why.
    fn run_patch(&mut self, patch: Json) -> bool {
        self.patch_effect(patch).is_ok()
    }

    /// `path` is the place of the object that holds the value.
    pub(crate) fn write_effect_value(&mut self, path: &[String], value: &FieldValue, shown: &Json) {
        let key = value.field.key;
        let holder = self
            .effect
            .as_ref()
            .and_then(|effect| effect.read_part(path));
        if let Some(holder) = holder {
            let written = values::write_shown(value, shown, &holder[key]);
            let mut place = path.to_vec();
            place.push(key.to_owned());
            self.run_patch(patch_at(&place, written));
        }
    }

    pub(crate) fn remove_effect_part(&mut self, path: &[String]) {
        if let [_, emitter] = path {
            self.delete_emitter(emitter);
        } else {
            self.run_patch(patch_at(path, Json::Null));
        }
    }

    pub(crate) fn run_effect_button(&mut self, path: &[String], button: FieldButton) {
        match button {
            FieldButton::Save => self.save_all(),
            FieldButton::Reset => {
                if let Some(effect) = &self.effect {
                    let params = json_object! { "Path": effect.path.as_str() };
                    self.run("particle_reset", &params);
                }
            }
            FieldButton::Play => self.play_effect_from_start(),
            FieldButton::Record => self.record_effect(EFFECT_RECORDING_SEC),
            FieldButton::Add => {
                if let [_, emitter] = path
                    && let Some(effect) = self.effect.as_mut()
                {
                    effect.selected_emitter = Some(emitter.clone());
                    self.ask_for_effect_part();
                } else {
                    self.add_emitter(None);
                }
            }
        }
    }
    pub(crate) fn describe_effect_recording(&self) -> String {
        if let Some(share) = self.commands.recorded_share() {
            let percent = format!("{:.0}", share * 100.0);
            return self.text_with("editor.effect.recording", [("percent", percent.into())]);
        }
        let seconds = [("seconds", EFFECT_RECORDING_SEC.into())];
        self.text_with("editor.effect.record", seconds)
    }

    /// At its start an effect shows nothing, so it plays.
    pub(crate) fn play_effect_from_start(&mut self) {
        let shown = self.effect.as_ref().map(OpenEffect::shown_emitters);
        self.show_only_emitters(shown.unwrap_or_default());
        self.set_paused(false);
    }
    fn show_only_emitters(&mut self, names: Vec<String>) {
        if names.is_empty() {
            self.say("editor.effect.one_emitter");
        } else if let Some(effect) = &self.effect {
            let params = json_object! { "Path": effect.path.as_str(), "OnlyEmitters": names };
            self.run("particle_play", &params);
        }
    }
    pub(crate) fn toggle_emitter(&mut self, name: &str) {
        let Some(effect) = &self.effect else {
            return;
        };
        let mut shown = effect.shown_emitters();
        if effect.hidden_emitters.iter().any(|hidden| hidden == name) {
            shown.push(name.to_owned());
        } else {
            shown.retain(|other| other != name);
        }
        self.show_only_emitters(shown);
    }

    /// With its starting values, or as a copy.
    pub(crate) fn add_emitter(&mut self, copy_of: Option<&str>) {
        let Some(effect) = &self.effect else {
            return;
        };
        let name = effect.name_new_emitter(copy_of);
        let mut started = Json::object();
        if let Some(copied) = copy_of {
            started.set("CopyOf", copied);
        }
        let patch = patch_at(&rows::part(&["Emitters", &name]), started);
        if self.run_patch(patch) {
            self.say_with("editor.status.added", [("name", name.as_str().into())]);
            self.select_emitter(Some(name));
        }
    }
    pub(crate) fn delete_emitter(&mut self, name: &str) {
        let patch = patch_at(&rows::part(&["Emitters", name]), Json::Null);
        if self.run_patch(patch) {
            let keys = self.describe_key(ShortcutCommand::Undo);
            self.say_with(
                "editor.status.deleted",
                [("name", name.into()), ("keys", keys.into())],
            );
        }
    }
    pub(crate) fn rename_emitter(&mut self, name: &str, new_name: &str) -> Result<()> {
        let place = rows::part(&["Emitters", name, "Name"]);
        self.patch_effect(patch_at(&place, new_name.into()))?;
        self.select_emitter(Some(new_name.to_owned()));
        Ok(())
    }
    pub(crate) fn select_emitter(&mut self, name: Option<String>) {
        if let Some(effect) = self.effect.as_mut() {
            effect.selected_emitter = name;
        }
    }

    /// A list of what the selected emitter can get, and of a new emitter.
    pub(crate) fn ask_for_effect_part(&mut self) {
        let Some(effect) = &self.effect else {
            return;
        };
        let mut choices = Vec::new();
        let mut title = self.text("editor.dialog.add_to_effect");
        if let Some(emitter) = &effect.selected_emitter {
            title = self.text_with(
                "editor.dialog.add_to_emitter",
                [("name", emitter.as_str().into())],
            );
            for (section, place, kind) in effect.list_missing_parts(emitter) {
                let values: Vec<_> = section.info.fields.iter().map(|field| field.key).collect();
                choices.push(DialogChoice {
                    label: section.info.name.to_owned(),
                    detail: format!("{}: {}", self.text(kind), values.join(", ")),
                    tile: None,
                    run: Box::new(move |cx, _| {
                        cx.run_patch(patch_at(&place, Json::object()));
                    }),
                });
            }
        }
        choices.push(DialogChoice {
            label: self.text("editor.effect.new_emitter"),
            detail: effect.name_new_emitter(None),
            tile: None,
            run: Box::new(|cx, _| cx.add_emitter(None)),
        });
        self.open_dialog(Picker {
            title,
            confirm: "editor.dialog.add",
            choices,
            clear: None,
        });
    }
}
