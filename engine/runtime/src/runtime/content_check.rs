//! Reads every JSON file of `engine://` and `game://` as the running game would, and lists what is wrong with them.

use std::collections::BTreeSet;

use plana_ai::behavior::BehaviorDescription;
use plana_anim::graph::AnimationGraph;
use plana_asset::builtin_primitives::is_builtin_asset_path;
use plana_audio::SoundCue;
use plana_core::asset_path::{PREFAB_SUFFIX, PrefabPath};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{FieldFilter, FieldValue as _, Reflect as _};
use plana_core::string_id::StringId;
use plana_gameplay::interaction::{Interactable, InteractionActionNames};
use plana_particles::effect::Effect;
use plana_ui::components::InputPrompt;
use plana_ui::{EDITOR_SCREEN_FOLDER, EDITOR_STRING_TABLE_FOLDER, UiPurpose, list_style_files};
use plana_world::input::actions::InputBindingsParams;
use plana_world::prefab::PrefabTemplate;
use plana_world::scene::load_scene;
use plana_world::tuning_file::{check_tuning_file, find_tuning_by_file_path, tuning_file_path};
use plana_world::world::World;

use super::Runtime;
use super::particle_edits::EFFECT_SUFFIX;
use crate::sequences::format::SequenceDescription;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ContentProblem {
    pub path: String,
    pub message: String,
}

#[derive(Clone, Debug, Default)]
pub struct ContentCheck {
    pub checked_files: usize,
    pub problems: Vec<ContentProblem>,
}

const LOCAL_ENGINE_CONTENT: &str = "engine://local/";

/// The cooker reads or writes the first ones and stops the build at a wrong one; only the tools read playtests.
const SUFFIXES_READ_ELSEWHERE: [&str; 7] = [
    ".material.json",
    ".cook.json",
    ".avatar.json",
    ".water.json",
    ".shore.json",
    ".terrain.json",
    ".playtest.json",
];

/// The Editor alone knows the types that its screens bind.
fn is_read_elsewhere(path: &str) -> bool {
    path.contains("://cooked/")
        || path.starts_with(EDITOR_SCREEN_FOLDER)
        || SUFFIXES_READ_ELSEWHERE
            .iter()
            .any(|suffix| path.ends_with(suffix))
}

fn is_string_table(path: &str) -> bool {
    path.contains("://localization/") || path.starts_with(EDITOR_STRING_TABLE_FOLDER)
}

fn check_format<T: JsonDocument>(path: &str, root: &Json) -> Result<()> {
    T::parse(root, path).map(|_| ())
}

fn check_tuning(game: &World, path: &str, root: &Json) -> Result<()> {
    if let Some(slot) = find_tuning_by_file_path(game, path) {
        return check_tuning_file(slot, root.clone());
    }
    let mut known: Vec<_> = game.tunings().iter().map(tuning_file_path).collect();
    known.sort();
    let problem = describe_unknown_name("tuning file", path, &known);
    Err(Error::new(ErrorCode::NotFound, problem))
}

fn check_prefab(game: &World, files: &dyn Files, path: &str) -> Result<()> {
    let prefab = PrefabTemplate::read_file(game, files, &PrefabPath::from_text(path))?;
    let (names, bindings) = (
        interaction_actions(game),
        game.tuning::<InputBindingsParams>(),
    );
    let interactables = prefab
        .entities
        .iter()
        .filter_map(|entity| entity.components.get(Interactable::NAME));
    for fields in interactables {
        Interactable::from_json(fields, FieldFilter::Saved)?.check_actions(names, bindings)?;
    }
    Ok(())
}

fn check_scene(game: &World, root: &Json) -> Result<()> {
    let mut trial = World::new(game.entities().seed());
    game.register_components_in(&mut trial);
    trial.prefabs = game.prefabs.clone();
    load_scene(&mut trial, root)?;
    let (names, bindings) = (
        interaction_actions(game),
        game.tuning::<InputBindingsParams>(),
    );
    let interactables = trial.query::<&Interactable>();
    interactables
        .iter()
        .try_for_each(|interactable| interactable.check_actions(names, bindings))
}

fn interaction_actions(game: &World) -> &InteractionActionNames {
    game.resource()
        .expect("register_interaction_types sets the names")
}

fn check_input_prompts(screen: &Json, bindings: &InputBindingsParams) -> Result<()> {
    for entity in screen["entities"].elements() {
        let prompt = &entity["components"][InputPrompt::NAME];
        if let Some(action) = StringId::named(prompt.str_or("action", "")) {
            bindings
                .check_action_name(action)
                .context("'InputPrompt'")?;
        }
    }
    Ok(())
}

fn collect_content_paths<'a>(value: &'a Json, found: &mut BTreeSet<&'a str>) {
    if let Some(text) = value.as_str() {
        if text.starts_with("engine://") || text.starts_with("game://") {
            found.insert(text);
        }
        return;
    }
    let inside = value.elements().iter().chain(value.members().values());
    inside.for_each(|value| collect_content_paths(value, found));
}

impl Runtime {
    /// With a game open, `engine://local/` is left out: it lies on some computers only, and no game may be packaged with
    /// it. Without one it is read too.
    pub fn check_content(&self) -> ContentCheck {
        // Compared by their listed names: Windows opens a file whose name differs in upper and lower case.
        let roots = ["engine://", "game://"].into_iter();
        let paths: BTreeSet<String> = roots
            .flat_map(|root| self.files.list_files(root, "", true))
            .collect();
        let mut check = ContentCheck::default();
        for path in &paths {
            let is_json = std::path::Path::new(path)
                .extension()
                .is_some_and(|extension| extension == "json");
            let is_of_no_game = self.game.is_some() && path.starts_with(LOCAL_ENGINE_CONTENT);
            if !is_json || is_read_elsewhere(path) || is_of_no_game {
                continue;
            }
            check.checked_files += 1;
            if let Err(problem) = self.check_content_file(path, &paths) {
                check.problems.push(ContentProblem {
                    path: path.clone(),
                    message: problem.message,
                });
            }
        }
        // One style can fill in what the other file leaves out, so the files are read together.
        let wrong_styles = self
            .ui
            .world
            .check_styles()
            .unwrap_or_else(|error| vec![error]);
        for problem in wrong_styles {
            check.problems.push(ContentProblem {
                path: "UI styles".to_owned(),
                message: problem.message,
            });
        }
        check
    }

    fn check_content_file(&self, path: &str, paths: &BTreeSet<String>) -> Result<()> {
        let root = &self.files.read_json(path)?;
        let ui = &self.ui.world;
        let ends_with = |suffix| path.ends_with(suffix);
        if ends_with(PREFAB_SUFFIX) {
            check_prefab(&self.world, &*self.files, path)?;
        } else if ends_with(".scene.json") {
            check_scene(&self.world, root)?;
        } else if ends_with(".ui.json") {
            ui.check_screen(path, root, Some(&self.world))?;
            check_input_prompts(root, self.world.tuning())?;
        } else if ends_with(".animgraph.json") {
            check_format::<AnimationGraph>(path, root)?;
        } else if ends_with(".behavior.json") {
            check_format::<BehaviorDescription>(path, root)?;
        } else if ends_with(EFFECT_SUFFIX) {
            check_format::<Effect>(path, root)?;
        } else if ends_with(".sequence.json") {
            check_format::<SequenceDescription>(path, root)?;
        } else if ends_with(".soundcue.json") {
            check_format::<SoundCue>(path, root)?;
        } else if path.contains("://tuning/") {
            check_tuning(&self.world, path, root)?;
        } else if is_string_table(path) {
            // A text that players read may show a path as an example.
            return ui.check_string_table(path, root);
        } else if !list_style_files(UiPurpose::Runtime).contains(&path) {
            let problem = "nothing in the engine reads this file: neither its name's ending nor its folder is a known one";
            return Err(Error::new(ErrorCode::NotFound, problem));
        }
        self.check_paths_in(root, paths)
    }

    fn check_paths_in(&self, root: &Json, paths: &BTreeSet<String>) -> Result<()> {
        let exists = |path: &str| {
            let is_cooked = || {
                let cooked = self.assets.cooked_path(path);
                cooked.is_some_and(|cooked| self.files.exists(&cooked))
            };
            paths.contains(path)
                || is_cooked()
                || self.assets.cooked_model(path).is_some()
                || is_builtin_asset_path(path)
        };
        let mut named = BTreeSet::new();
        collect_content_paths(root, &mut named);
        let missing: Vec<_> = named
            .into_iter()
            .filter(|path| !exists(path))
            .map(|path| format!("'{path}'"))
            .collect();
        if missing.is_empty() {
            return Ok(());
        }
        let missing = missing.join(", ");
        let problem =
            format!("no such file or cooked asset (upper and lower case count): {missing}");
        Err(Error::new(ErrorCode::NotFound, problem))
    }
}
