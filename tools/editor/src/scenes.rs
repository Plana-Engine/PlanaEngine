//! Opens and saves scenes, and keeps what no file has yet from getting lost.

use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::error::Result;
use plana_core::files::Files as _;
use plana_core::hash::hash_bytes64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::scene_files::list_files_of;
use plana_platform::file_system::FileSystem;

use crate::content_kind::describe_file_name;
use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{DialogChoice, DialogTile, NewParticleEffect, Picker, SavePath, Unsaved};
use crate::entity_edits::read_uuids;
use crate::other_games::Reopen;
use crate::panels::Panels;
use crate::thumbnails::ThumbnailSource;

pub(crate) const SCENE_FOLDERS: [&str; 4] = [
    "engine://scenes",
    "game://scenes",
    "engine://local/scenes",
    "game://local/scenes",
];

/// Load Scene lists only the scenes in these folders.
pub fn is_in_scene_folder(path: &str) -> bool {
    let is_in = |folder: &str| {
        let rest = path.strip_prefix(folder);
        rest.is_some_and(|rest| rest.starts_with('/'))
    };
    SCENE_FOLDERS.into_iter().any(is_in)
}

/// The scene's own files only: the pictures of all scenes would be old with every edit of a prefab.
pub(crate) fn hash_files_of(files: &FileSystem, path: &str) -> Option<u64> {
    let mut content = Vec::new();
    for file in list_files_of(files, path) {
        content.append(&mut files.read_bytes(&file).ok()?);
    }
    Some(hash_bytes64(&content))
}

impl EditorContext<'_> {
    pub fn list_scenes(&self) -> Vec<String> {
        let files = self.runtime().files();
        let folders = SCENE_FOLDERS.iter();
        folders
            .flat_map(|folder| files.list_files(folder, SCENE_SUFFIX, true))
            .collect()
    }

    /// The tile of a file, in the group of its owner.
    fn make_file_choice(
        &self,
        path: &str,
        name: String,
        pick: impl FnOnce(&mut EditorContext) + 'static,
    ) -> DialogChoice {
        let group = if path.starts_with("engine://") {
            "editor.dialog.group_engine"
        } else {
            "editor.dialog.group_game"
        };
        let picture = ThumbnailSource {
            path: path.to_owned(),
            other_game: None,
            content_hash: hash_files_of(self.runtime().files(), path),
        };
        DialogChoice {
            label: path.to_owned(),
            detail: String::new(),
            tile: Some(DialogTile {
                group: self.text(group),
                name,
                picture,
            }),
            run: Box::new(move |cx, _| pick(cx)),
        }
    }

    /// Asks which finished effect the new one starts from, then for its path.
    pub(crate) fn ask_for_new_effect(&mut self) {
        let effects = self.runtime().list_effects().into_iter();
        let choices = effects.map(|copy_of| {
            let name = describe_file_name(&copy_of).to_owned();
            let pick = copy_of.clone();
            self.make_file_choice(&copy_of, name, move |cx| {
                cx.open_dialog(NewParticleEffect { copy_of: pick });
            })
        });
        let choices = choices.collect();
        self.open_dialog(Picker {
            title: self.text("editor.dialog.pick_effect"),
            confirm: "editor.dialog.pick",
            choices,
            clear: None,
        });
    }

    /// Those of the game first.
    pub(crate) fn list_scene_choices(&self) -> Vec<DialogChoice> {
        let game_group = self.text("editor.dialog.group_game");
        let open = self.runtime().scene_path();
        let choices = self.list_scenes().into_iter().map(|path| {
            let mut name = describe_file_name(&path).to_owned();
            if open == Some(path.as_str()) {
                name = self.text_with("editor.dialog.open_scene", [("name", name.into())]);
            }
            let pick = path.clone();
            let choice = self.make_file_choice(&path, name, move |cx| cx.pick_scene(&pick));
            (path.starts_with("engine://"), choice)
        });
        let (of_engine, mut all): (Vec<_>, Vec<_>) = choices.partition(|(is_engine, _)| *is_engine);
        all.extend(self.scenes_of_other_games().into_iter().map(|scene| {
            let picture = ThumbnailSource {
                path: scene.path.clone(),
                other_game: Some(scene.game.clone()),
                content_hash: self.hash_scene_of_other_game(&scene),
            };
            let choice = DialogChoice {
                label: picture.name(),
                detail: String::new(),
                tile: Some(DialogTile {
                    group: game_group.clone(),
                    name: scene.title(),
                    picture,
                }),
                run: Box::new(move |cx, _| cx.open_dialog(Reopen::new(scene))),
            };
            (false, choice)
        }));
        all.extend(of_engine);
        all.into_iter().map(|(_, choice)| choice).collect()
    }

    pub(crate) fn recent_scenes(&self) -> Vec<String> {
        let runtime = self.runtime();
        let game = runtime.game_name().unwrap_or_default();
        let recent = self.layout.recent_scenes.get(game).into_iter().flatten();
        recent
            .filter(|scene| runtime.scene_path() != Some(scene.as_str()))
            .cloned()
            .collect()
    }

    /// Opens the scene, first asking about unsaved work.
    pub fn pick_scene(&mut self, path: &str) {
        if let Some(scene) = self.find_other_game_of(path) {
            self.open_dialog(Reopen::new(scene));
            return;
        }
        let path = path.to_owned();
        self.ask_about_unsaved(WorkLostBy::OpeningAnotherScene, move |cx, _| {
            // The status bar says why it did not open.
            let _ = cx.load_scene(&path);
        });
    }
    pub fn load_scene(&mut self, path: &str) -> Result<()> {
        self.invoke("scene_load", &json_object! { "path": path })?;
        self.show_opened_scene(path);
        Ok(())
    }
    fn show_opened_scene(&mut self, path: &str) {
        self.pause_new_scene();
        self.selection.clear();
        self.say_with("editor.status.loaded", [("path", path.into())]);
        if let Some(module) = self.missing_game_module() {
            let values = [("path", path.into()), ("module", module.into())];
            self.say_with("editor.status.loaded_without_module", values);
        }
    }
    /// The game that the scene is of, when it is not the one that is open.
    pub(crate) fn missing_game_module(&self) -> Option<&str> {
        let required = self.world().required_game_module.as_deref()?;
        (self.runtime().game_name() != Some(required)).then_some(required)
    }
    /// A scene that opens is edited first. An effect shows nothing until it plays.
    pub(crate) fn pause_new_scene(&mut self) {
        if self.desk.starts_paused {
            let is_effect = self.runtime().find_open_effect().is_some();
            self.set_paused(!is_effect);
        }
    }

    pub(crate) fn make_new_scene_path(&self) -> String {
        let mount = self.new_file_mount();
        let files = self.runtime().files();
        let mut path = format!("{mount}://scenes/untitled{SCENE_SUFFIX}");
        for number in 2.. {
            if !files.exists(&path) {
                break;
            }
            path = format!("{mount}://scenes/untitled_{number}{SCENE_SUFFIX}");
        }
        path
    }

    /// Tunings and materials have files of their own, so a scene without one does not hold them back.
    pub(crate) fn has_only_settings_to_save(&self) -> bool {
        let work = UnsavedWork::find(self.runtime(), WorkLostBy::Quitting);
        work.scenes.is_empty() && !work.is_empty()
    }

    /// Returns what the status bar says.
    fn save_open_scene(&mut self) -> Result<String> {
        let runtime = self.runtime();
        let Some(path) = runtime.scene_path().map(str::to_owned) else {
            return Ok(self.text("editor.status.no_scene_file"));
        };
        let is_unchanged = runtime.files().exists(&path)
            && runtime.scene_edits().is_empty()
            && !runtime.unsaved_effects().contains_key(path.as_str());
        if is_unchanged {
            return Ok(self.text_with("editor.status.scene_unchanged", [("path", path.into())]));
        }
        let saved = self.invoke("scene_save", &Json::object())?;
        Ok(self.describe_saved(&format!("'{path}'"), &saved))
    }

    pub(crate) fn save_scene_as(&mut self, path: &str) -> Result<()> {
        let runtime = self.runtime();
        let left = runtime.scene_path().map(str::to_owned);
        if left.as_deref() == Some(path) {
            self.save_all();
            return Ok(());
        }
        let is_effect = runtime.find_open_effect().is_some();
        let saved = self.invoke("scene_save", &json_object! { "path": path })?;
        if is_effect {
            self.open_saved_effect(left.as_deref(), path)?;
        } else {
            let skipped = read_uuids(&saved["skipped_uuids"]);
            self.runtime_mut().continue_scene_in(path, &skipped);
        }
        let status = self.describe_saved(&format!("'{path}'"), &saved);
        self.save_all_but_scene(Ok(status));
        Ok(())
    }
    /// The world names the effect that it shows by its path, so the new file is opened.
    fn open_saved_effect(&mut self, left: Option<&str>, path: &str) -> Result<()> {
        // The new file has the changes now, and the one left behind keeps what it had. This is no undo step: an undo
        // would put the changes into a file that is not open any more.
        let runtime = self.runtime_mut();
        if let Some(left) = left.filter(|left| runtime.unsaved_effects().contains_key(left)) {
            runtime.reset_effect(left)?;
        }
        self.load_scene(path)
    }

    pub(crate) fn save_all(&mut self) {
        let scene = self.save_open_scene();
        self.save_all_but_scene(scene);
    }

    fn save_all_but_scene(&mut self, scene: Result<String>) {
        let mut warnings = Vec::new();
        let mut saved_effects = String::new();
        let runtime = self.runtime();
        // Of an effect that is open by itself the reason is told already.
        let failed = runtime.scene_path().filter(|_| scene.is_err());
        let effects = runtime.unsaved_effects().into_keys();
        let effects: Vec<_> = effects
            .filter(|path| Some(*path) != failed)
            .map(str::to_owned)
            .collect();
        for path in effects {
            match self.invoke("particle_save", &json_object! { "path": path.as_str() }) {
                Ok(_) => saved_effects.push_str(&format!(" + '{path}'")),
                Err(error) => warnings.push(format!("{path} ({})", error.message)),
            }
        }
        let work = UnsavedWork::find(self.runtime(), WorkLostBy::Quitting);
        let materials = work.materials;
        let tunings: Vec<_> = work.tunings.iter().map(|name| (*name).to_owned()).collect();
        let mut save_each = |command, key: &str, names: Vec<String>| {
            let mut count = 0;
            for name in names {
                let mut params = Json::object();
                params.set(key, name.as_str());
                match self.invoke(command, &params) {
                    Ok(_) => count += 1,
                    Err(error) => warnings.push(format!("{name} ({})", error.message)),
                }
            }
            count
        };
        let counts = [
            (
                save_each("tuning_save", "domain", tunings),
                "editor.status.saved_tuning",
            ),
            (
                save_each("material_save", "path", materials),
                "editor.status.saved_materials",
            ),
        ];

        match scene {
            Ok(text) if warnings.is_empty() => self.show_status(text),
            Ok(text) => self.show_error(text),
            Err(error) => {
                let reason = [("reason", error.message.into())];
                self.show_error(self.text_with("editor.status.save_failed", reason));
            }
        }
        self.add_status(&saved_effects);
        for (count, text) in counts {
            if count > 0 {
                let text = self.text_with(text, [("count", count.into())]);
                self.add_status(&text);
            }
        }
        if !warnings.is_empty() {
            let reason = [("reason", warnings.join("; ").into())];
            let text = self.text_with("editor.status.save_warning", reason);
            self.add_status(&text);
        }
    }

    /// What the status bar says about the answer of `scene_save` or of another command that saves.
    pub(crate) fn describe_saved(&self, name: &str, saved: &Json) -> String {
        let name = [("name", name.into())];
        let mut text = self.text_with("editor.status.saved", name);
        let skipped = saved["skipped_uuids"].elements().len();
        if skipped > 0 {
            let note = self.text_with("editor.status.save_skipped", [("count", skipped.into())]);
            text += &format!("; {note}");
        }
        for prefab in saved["prefabs"].elements() {
            let count = |key: &str| prefab[key].as_u32().unwrap_or(0);
            let values = [
                ("path", prefab["path"].clone()),
                ("count", count("live_instances").into()),
            ];
            text += &self.text_with("editor.status.saved_prefab", values);
            let overruled = count("overruled_values");
            if overruled > 0 {
                let count = [("count", overruled.into())];
                let note = self.text_with("editor.status.save_overruled", count);
                text += &format!("; {note}");
            }
        }
        text
    }

    pub(crate) fn stops_ai_work(&self, step: WorkLostBy) -> bool {
        step == WorkLostBy::Quitting && self.desk.ai_works
    }

    /// Runs `then` at once when the step loses nothing. Else a dialog asks first.
    pub(crate) fn ask_about_unsaved(
        &mut self,
        step: WorkLostBy,
        then: impl FnOnce(&mut EditorContext, &mut Panels) + 'static,
    ) {
        self.finish_typing();
        self.later(move |cx, panels| {
            if UnsavedWork::find(cx.runtime(), step).is_empty() && !cx.stops_ai_work(step) {
                then(cx, panels);
            } else {
                cx.open_dialog(Unsaved {
                    step,
                    then: Some(Box::new(then)),
                });
            }
        });
    }

    pub(crate) fn save_unsaved_and_go_on(&mut self, step: WorkLostBy, then: EditorTask) {
        let runtime = self.runtime();
        if runtime.scene_path().is_none() && !runtime.scene_edits().is_empty() {
            self.open_dialog(SavePath::new(Some((step, then))));
            return;
        }
        self.save_all();
        let runtime = self.runtime();
        let is_left_scene_unsaved =
            runtime.scene_edits().is_empty() && !runtime.unsaved_scenes().is_empty();
        if step != WorkLostBy::LeavingOpenScene && is_left_scene_unsaved {
            // Those of the scene that the play began in can be saved once it is open again.
            self.return_to_editing();
            self.save_all();
        }
        if UnsavedWork::find(self.runtime(), step).is_empty() {
            self.tasks.push_back(then);
            return;
        }
        let reason = self.status.text.clone();
        self.later(move |cx, panels| {
            let dialog = Unsaved {
                step,
                then: Some(then),
            };
            panels.dialog.open(cx, Box::new(dialog), Some(reason));
        });
    }

    pub(crate) fn discard_effect_edits(&mut self) {
        let effects = self.runtime().unsaved_effects().into_keys();
        let effects: Vec<_> = effects.map(str::to_owned).collect();
        for path in effects {
            if let Err(error) = self.runtime_mut().reset_effect(&path) {
                self.show_error(error.message);
            }
        }
    }

    pub(crate) fn recover_leftover_edits(&mut self) -> Result<()> {
        let restored = self.invoke("scene_recover", &json_object! { "action": "restore" })?;
        let path = self.runtime().scene_path().unwrap_or_default().to_owned();
        self.show_opened_scene(&path);
        self.say("editor.status.restored");
        let skipped = restored["skipped_edit_entities"].elements().len();
        if skipped > 0 {
            let count = [("count", skipped.into())];
            let note = self.text_with("editor.status.restore_skipped", count);
            self.add_status(&format!("; {note}"));
        }
        if restored["others_waiting"].as_u32().unwrap_or(0) > 0 {
            let note = self.text("editor.status.restore_others");
            self.add_status(&format!("; {note}"));
        }
        for problem in restored["problems"].elements() {
            let problem = problem.as_str().unwrap_or_default();
            self.add_status(&format!("; {problem}"));
        }
        if let Some(path) = restored["kept_in"].as_str() {
            let note = self.text_with("editor.status.restore_kept", [("path", path.into())]);
            self.add_status(&format!("; {note}"));
        }
        Ok(())
    }
}
