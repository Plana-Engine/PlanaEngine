//! Dialogs that ask for the path of a file.

use std::path::Path;

use plana_agent::unsaved::WorkLostBy;
use plana_core::asset_path::PREFAB_SUFFIX;
use plana_core::asset_path::{AssetPath, SCENE_SUFFIX};
use plana_core::files::Files as _;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_platform::file_system::FileSystem;

use super::rename::{describe_target, show_only_target};
use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{ChoiceList, Dialog, DialogState, EditorDialog, Next};
use crate::names::PARTICLE_EFFECT_SUFFIX;
use crate::scenes::is_in_scene_folder;

/// Where a file goes, and what kind it is, when a person types only its name.
#[derive(Clone, Copy, Debug)]
pub struct PathDefaults {
    pub mount: &'static str,
    pub folder: &'static str,
    pub suffix: &'static str,
}

const SCENE: (&str, &str) = ("scenes", SCENE_SUFFIX);
const PREFAB: (&str, &str) = ("prefabs", PREFAB_SUFFIX);
const PARTICLE_EFFECT: (&str, &str) = ("particles", PARTICLE_EFFECT_SUFFIX);

/// The whole path that a person means. `None` while no file is named.
pub fn complete_file_path(typed: &str, defaults: PathDefaults) -> Option<String> {
    let mut path = typed.trim().replace('\\', "/");
    if path.is_empty() || path.ends_with('/') {
        return None;
    }
    let suffixes = [SCENE_SUFFIX, PREFAB_SUFFIX, PARTICLE_EFFECT_SUFFIX];
    if !suffixes.iter().any(|suffix| path.ends_with(suffix)) {
        // ".scene" and ".json" are the start and the end of the suffix.
        for part in [".json", defaults.suffix.trim_end_matches(".json")] {
            if let Some(shorter) = path.strip_suffix(part) {
                path.truncate(shorter.len());
            }
        }
        path.push_str(defaults.suffix);
    }
    if file_name(&path).starts_with('.') {
        return None;
    }
    let PathDefaults { mount, folder, .. } = defaults;
    if path.contains(':') || path.starts_with('/') {
        Some(path)
    } else if path.starts_with(&format!("{folder}/")) {
        Some(format!("{mount}://{path}"))
    } else {
        Some(format!("{mount}://{folder}/{path}"))
    }
}

/// A file manager copies the path of a file on disk, and in quotes.
fn read_typed_path(files: &FileSystem, typed: &str) -> String {
    let typed = typed.trim();
    let unquoted = typed
        .strip_prefix('"')
        .and_then(|rest| rest.strip_suffix('"'));
    let typed = unquoted.unwrap_or(typed);
    let content_path = files.find_content_path(Path::new(typed));
    content_path.unwrap_or_else(|| typed.to_owned())
}

fn complete_typed(
    cx: &EditorContext,
    typed: &str,
    kind: (&'static str, &'static str),
) -> Option<String> {
    let typed = read_typed_path(cx.runtime().files(), typed);
    let defaults = PathDefaults {
        mount: cx.new_file_mount(),
        folder: kind.0,
        suffix: kind.1,
    };
    complete_file_path(&typed, defaults)
}

/// Says which file the typed text means.
fn show_path(cx: &EditorContext, state: &DialogState, path: Option<&str>, view: &mut EditorDialog) {
    view.show_field = true;
    view.confirm_disabled = path.is_none();
    let Some(path) = path else {
        if !state.text.trim().is_empty() {
            view.add_styled_line(cx.text("editor.dialog.no_file_name"), "editor_error");
        }
        return;
    };
    if path != state.text {
        let path = [("path", path.into())];
        view.add_styled_line(cx.text_with("editor.dialog.saved_as", path), "editor_muted");
    }
    if path.ends_with(SCENE_SUFFIX) && !is_in_scene_folder(path) {
        view.add_styled_line(cx.text("editor.dialog.not_listed"), "editor_question");
    }
}

/// Asks where to save the open file.
pub struct SavePath {
    /// Goes on with this once nothing that the step would lose is left.
    pub then: Option<(WorkLostBy, EditorTask)>,
    /// Files that the open scene uses too: the save changes them all the same.
    shared_prefabs: String,
    /// The person was asked whether to replace this file. Confirming the same path again replaces it.
    replace_asked_for: Option<String>,
}

impl SavePath {
    pub fn new(then: Option<(WorkLostBy, EditorTask)>) -> Self {
        Self {
            then,
            shared_prefabs: String::new(),
            replace_asked_for: None,
        }
    }
    fn complete(cx: &EditorContext, state: &DialogState) -> Option<String> {
        let kind = match cx.runtime().scene_path() {
            Some(path) if path.ends_with(PREFAB_SUFFIX) => PREFAB,
            Some(path) if path.ends_with(PARTICLE_EFFECT_SUFFIX) => PARTICLE_EFFECT,
            _ => SCENE,
        };
        complete_typed(cx, &state.text, kind)
    }
}

impl Dialog for SavePath {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let runtime = cx.runtime();
        let open = runtime.scene_path().map(str::to_owned);
        let prefabs = runtime.prefab_files_of_save(runtime.scene_edits().clone());
        let prefabs: Vec<_> = prefabs.iter().map(AssetPath::as_str).collect();
        self.shared_prefabs = prefabs.join(", ");
        state.text = open.unwrap_or_else(|| cx.make_new_scene_path());
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.scene_path");
        view.add_line(cx.text("editor.dialog.save_scene_to"));
        let path = Self::complete(cx, state);
        show_path(cx, state, path.as_deref(), view);
        if !self.shared_prefabs.is_empty() {
            let prefabs = [("prefabs", self.shared_prefabs.as_str().into())];
            view.add_styled_line(
                cx.text_with("editor.dialog.saves_prefabs", prefabs),
                "editor_question",
            );
        }
        if path.is_some() && path == self.replace_asked_for {
            view.add_styled_line(cx.text("editor.dialog.replace_question"), "editor_question");
            view.confirm = cx.text("editor.dialog.replace");
        } else {
            view.confirm = cx.text("editor.dialog.save");
        }
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(path) = Self::complete(cx, state) else {
            return Next::Stay;
        };
        let runtime = cx.runtime();
        let is_other_file = runtime.scene_path() != Some(path.as_str());
        if is_other_file
            && self.replace_asked_for.as_ref() != Some(&path)
            && runtime.files().exists(&path)
        {
            self.replace_asked_for = Some(path);
            return Next::Stay;
        }
        if let Err(error) = cx.save_scene_as(&path) {
            return state.fail(error.message);
        }
        if let Some((step, then)) = self.then.take() {
            cx.save_unsaved_and_go_on(step, then);
        }
        Next::Close
    }
    fn confirm_saves(&self, _cx: &EditorContext) -> bool {
        true
    }
}

pub struct LoadScene;

impl LoadScene {
    /// The scene that is typed when none in the list matches.
    fn complete(cx: &EditorContext, state: &DialogState) -> Option<String> {
        let is_picked = state.choices.as_ref().is_some_and(ChoiceList::has_matches);
        if is_picked {
            return None;
        }
        complete_typed(cx, &state.text, SCENE)
    }
}

impl Dialog for LoadScene {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        state.choices = Some(ChoiceList::new(cx.list_scene_choices()));
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.load_scene");
        view.confirm = cx.text("editor.dialog.load");
        view.confirm_disabled &= Self::complete(cx, state).is_none();
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(path) = Self::complete(cx, state) else {
            return state.run_picked(cx);
        };
        // Before the question about unsaved changes, which would be asked for nothing.
        if let Err(error) = cx.runtime().files().read_json(&path) {
            return state.fail(error.message);
        }
        cx.pick_scene(&path);
        Next::Close
    }
}

/// The entity's name as the name of a file.
fn make_file_name(name: &str) -> String {
    let letters = name.to_ascii_lowercase();
    let is_kept = |letter: char| !letter.is_ascii() || letter.is_ascii_alphanumeric();
    let name: String = letters
        .chars()
        .map(|letter| if is_kept(letter) { letter } else { '_' })
        .collect();
    if name.is_empty() {
        "prefab".to_owned()
    } else {
        name
    }
}

/// Makes a prefab file of an entity.
pub struct MakePrefab {
    pub target: Uuid,
}

impl Dialog for MakePrefab {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let world = cx.world();
        let target = world.entities().find_by_uuid(self.target);
        let name = make_file_name(target.map_or("", |entity| world.name_of(entity)));
        let mount = cx.new_file_mount();
        state.text = format!("{mount}://prefabs/{name}{PREFAB_SUFFIX}");
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        let name = [("name", describe_target(cx, self.target).into())];
        view.title = cx.text_with("editor.dialog.make_prefab", name);
        view.add_line(cx.text("editor.dialog.make_prefab_as"));
        view.hint = StringId::new("editor.dialog.prefab_hint");
        show_only_target(cx, self.target, view);
        view.add_styled_line(cx.text("editor.dialog.make_prefab_note"), "editor_muted");
        show_path(
            cx,
            state,
            complete_typed(cx, &state.text, PREFAB).as_deref(),
            view,
        );
        view.confirm = cx.text("editor.dialog.make");
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(path) = complete_typed(cx, &state.text, PREFAB) else {
            return Next::Stay;
        };
        let params = json_object! { "uuid": self.target.to_string(), "path": path.as_str() };
        if let Err(error) = cx.invoke("prefab_create", &params) {
            return state.fail(error.message);
        }
        cx.select_uuids(&[self.target]);
        cx.say_with("editor.status.made_prefab", [("path", path.into())]);
        Next::Close
    }
}

/// Makes a prefab file that changes another one.
pub struct MakePrefabVariant {
    pub base: String,
}

impl Dialog for MakePrefabVariant {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let name = file_name(&self.base);
        let name = name.strip_suffix(PREFAB_SUFFIX).unwrap_or(name);
        let mount = cx.new_file_mount();
        state.text = format!("{mount}://prefabs/{name}_variant{PREFAB_SUFFIX}");
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.make_variant");
        view.hint = StringId::new("editor.dialog.prefab_hint");
        let name = [("name", file_name(&self.base).into())];
        view.add_line(cx.text_with("editor.dialog.make_variant_as", name));
        for note in [
            "editor.dialog.make_variant_note",
            "editor.dialog.make_variant_rest",
        ] {
            view.add_styled_line(cx.text(note), "editor_muted");
        }
        show_path(
            cx,
            state,
            complete_typed(cx, &state.text, PREFAB).as_deref(),
            view,
        );
        view.confirm = cx.text("editor.dialog.make");
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(path) = complete_typed(cx, &state.text, PREFAB) else {
            return Next::Stay;
        };
        let params = json_object! { "base": self.base.as_str(), "path": path.as_str() };
        if let Err(error) = cx.invoke("prefab_create_variant", &params) {
            return state.fail(error.message);
        }
        cx.open_file_window(&path);
        if !cx.status.is_error {
            cx.say_with("editor.status.made_prefab", [("path", path.into())]);
        }
        Next::Close
    }
}

/// Makes the file of a particle effect as a copy of a finished one, and opens it.
pub struct NewParticleEffect {
    pub copy_of: String,
}

impl Dialog for NewParticleEffect {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let mount = cx.new_file_mount();
        state.text = format!("{mount}://particles/new_effect{PARTICLE_EFFECT_SUFFIX}");
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.new_effect");
        view.hint = StringId::new("editor.dialog.effect_hint");
        let name = [("name", file_name(&self.copy_of).into())];
        view.add_line(cx.text_with("editor.dialog.new_effect_as", name));
        view.add_styled_line(cx.text("editor.dialog.new_effect_note"), "editor_muted");
        let path = complete_typed(cx, &state.text, PARTICLE_EFFECT);
        show_path(cx, state, path.as_deref(), view);
        view.confirm = cx.text("editor.dialog.make");
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(path) = complete_typed(cx, &state.text, PARTICLE_EFFECT) else {
            return Next::Stay;
        };
        let params = json_object! { "path": path.as_str(), "copy_of": self.copy_of.as_str() };
        if let Err(error) = cx.invoke("particle_create", &params) {
            return state.fail(error.message);
        }
        cx.open_file_window(&path);
        if !cx.status.is_error {
            cx.say_with("editor.status.created", [("name", path.into())]);
        }
        Next::Close
    }
}
