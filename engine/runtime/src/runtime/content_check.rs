//! Reads every JSON file and vector image of `engine://` and `game://` as the running game would, and the content paths in the code of the
//! game, and lists what is wrong with them.

use std::collections::BTreeSet;
use std::path::Path;

use plana_ai::behavior::BehaviorDescription;
use plana_anim::graph::AnimationGraph;
use plana_asset::builtin_primitives::is_builtin_asset_path;
use plana_asset::named_assets::{
    AssetName, EDITOR_CONTENT_PREFIX, FOLDERS_WITHOUT_GAME_CODE, find_quoted_names, is_code,
};
use plana_audio::SoundCue;
use plana_core::asset_path::{
    PREFAB_SUFFIX, ParticleEffectPath, PrefabPath, SCENE_SUFFIX, VECTOR_IMAGE_SUFFIX, write_in_code,
};
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{FieldFilter, FieldValue as _, Reflect as _};
use plana_core::scene_files::{read_scene, scene_of_entity_file};
use plana_core::string_id::StringId;
use plana_gameplay::input_names::InputActionNames;
use plana_gameplay::interaction::{Interactable, InteractionActionNames};
use plana_gameplay::save_game::Saved;
use plana_input::actions::InputBindingsParams;
use plana_particles::effect::Effect;
use plana_physics::character::CharacterMovement;
use plana_physics::components::{Collider, Sensor};
use plana_platform::disk::read_file;
use plana_platform::pak::PakSource;
use plana_ui::components::{Button, ButtonShortcut, InputPrompt, KeyButton, Text};
use plana_ui::{EDITOR_SCREEN_FOLDER, EDITOR_STRING_TABLE_FOLDER, UiPurpose, list_style_files};
use plana_world::components::ParticleEffect;
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::prefab::{Prefab, PrefabTemplate};
use plana_world::scene::load_scene;
use plana_world::system::{Stage as _, SystemStage};
use plana_world::tuning_file::{check_tuning_file, find_tuning_by_file_path, tuning_file_path};
use plana_world::world::World;

use super::Runtime;
use super::particle_edits::EFFECT_SUFFIX;
use crate::game_build::has_own_code;
use crate::sequences::format::SequenceDescription;
use crate::vector_images::VectorImageReader;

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
    Err(Error::not_found(problem))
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
    for entity in &prefab.entities {
        let has = |name| entity.components.contains(name);
        check_shapes(
            has(CharacterMovement::NAME),
            has(Collider::NAME),
            has(Sensor::NAME),
        )
        .context(format!("'{}'", entity.name))?;
    }
    let played = prefab
        .entities
        .iter()
        .filter_map(|entity| entity.components.get(ParticleEffect::NAME));
    for fields in played {
        check_playback(
            files,
            &ParticleEffect::from_json(fields, FieldFilter::Saved)?,
        )?;
    }
    Ok(())
}

/// Why a save loses something of the prefab, when its root has no `Saved`. A component with a
/// transient field has said what a save leaves out of it. `written`: what the systems write.
fn find_what_a_save_loses(
    game: &World,
    prefab: &PrefabTemplate,
    written: &BTreeSet<&str>,
    is_in_scene: bool,
) -> Option<String> {
    let root = prefab.entities.first()?;
    if root.components.contains(Saved::NAME) {
        return None;
    }
    let mut own = prefab.entities.iter().flat_map(|entity| {
        let names = game.game_components().iter().copied();
        names.filter(|name| entity.components.contains(name))
    });
    let changes = |name: &str| {
        let info = game.pool_by_name(name).map(AnyPool::info);
        info.is_some_and(|info| info.fields.iter().all(|field| !field.flags.transient))
            && written.contains(name)
    };
    let reason = if let Some(name) = own.clone().find(|name| changes(name)) {
        format!("systems change its {name}, and a save would lose that")
    } else if !is_in_scene && let Some(name) = own.next() {
        format!(
            "it has the game's component {name} and no scene places it, so a save would lose what the game spawned"
        )
    } else {
        return None;
    };
    Some(format!(
        "{reason}: add \"Saved\": {{}} to the root '{}', or \"Saved\": {{\"kept\": false}} when it is to start over after loading",
        root.name
    ))
}

/// Physics only warns: a game may add either component while it runs.
fn check_shapes(has_character: bool, has_collider: bool, has_sensor: bool) -> Result<()> {
    if has_character && has_collider && !has_sensor {
        bail!(
            "a Collider beside a CharacterMovement blocks nothing: the character brings its own capsule. Remove the \
             Collider, or add a Sensor to find what is around the character"
        );
    }
    Ok(())
}

/// An effect file that is missing or wrong is told elsewhere.
fn check_playback(files: &dyn Files, played: &ParticleEffect) -> Result<()> {
    let Some(path) = played.effect_path.as_ref().map(ParticleEffectPath::as_str) else {
        return Ok(());
    };
    let root = files.read_json(path);
    let effect = root.and_then(|root| Effect::parse(&root, path));
    effect.map_or(Ok(()), |effect| effect.check_playback(played.playback))
}

/// The scene in a world of its own.
pub(super) fn load_beside(game: &World, root: &Json) -> Result<World> {
    let mut trial = World::new(game.entities().seed());
    game.register_components_in(&mut trial);
    trial.prefabs = game.prefabs.clone();
    load_scene(&mut trial, root)?;
    Ok(trial)
}

fn check_scene(game: &World, files: &dyn Files, trial: &World) -> Result<()> {
    let (names, bindings) = (
        interaction_actions(game),
        game.tuning::<InputBindingsParams>(),
    );
    let interactables = trial.query::<&Interactable>();
    interactables
        .iter()
        .try_for_each(|interactable| interactable.check_actions(names, bindings))?;
    for (entity, _) in &trial.query::<(EntityId, &CharacterMovement)>() {
        check_shapes(
            true,
            trial.has::<Collider>(entity),
            trial.has::<Sensor>(entity),
        )
        .context(format!("'{}'", trial.name_of(entity)))?;
    }
    let played = trial.query::<&ParticleEffect>();
    (played.iter()).try_for_each(|played| check_playback(files, played))
}

fn interaction_actions(game: &World) -> &InteractionActionNames {
    game.resource()
        .expect("register_interaction_types sets the names")
}

fn check_input_actions(screen: &Json, bindings: &InputBindingsParams) -> Result<()> {
    for entity in screen["entities"].elements() {
        type Check = fn(&InputBindingsParams, StringId) -> Result<()>;
        let checks: [(&str, Check); 3] = [
            (ButtonShortcut::NAME, InputBindingsParams::check_action_name),
            (InputPrompt::NAME, InputBindingsParams::check_name_of_keys),
            (KeyButton::NAME, InputBindingsParams::check_name_of_keys),
        ];
        for (component, check) in checks {
            let fields = &entity["components"][component];
            if let Some(action) = StringId::named(fields.str_or("action", "")) {
                check(bindings, action).context(format!("'{component}'"))?;
            }
        }
    }
    Ok(())
}

/// What a screen that opens may still leave open for a player.
fn check_screen_use(screen: &Json) -> Result<()> {
    // One with a preview_item is a part of the screens that list it.
    let is_part = screen.contains("preview_item");
    for entity in screen["entities"].elements() {
        let components = &entity["components"];
        if !is_part && !screen.contains("input_mode") && components.contains(Button::NAME) {
            bail!(
                "a screen with buttons says its input_mode: 'menu', where arrow keys and gamepads choose the buttons, or \
                 'game'"
            );
        }
        let written = components[Text::NAME]["args"].members().values();
        if let Some(text) = written
            .filter_map(Json::as_str)
            .find(|text| has_letters(text))
        {
            bail!(
                "'{}': '{text}' is written into the screen; players read the texts of content/localization, so give it \
                 a key there",
                entity.str_or("name", "")
            );
        }
    }
    Ok(())
}

fn has_letters(text: &str) -> bool {
    text.chars().any(char::is_alphabetic)
}

/// The strings of the code with letters that English does not have, each with its line. Messages for developers are in
/// English, so these are texts for players.
fn find_player_texts(code: &str) -> Vec<(usize, &str)> {
    let is_foreign = |letter: char| !letter.is_ascii() && letter.is_alphabetic();
    let mut found = Vec::new();
    for (index, line) in code.lines().enumerate() {
        let mut is_string = false;
        for part in line.split('"') {
            if !is_string && part.contains("//") {
                break;
            }
            if is_string && part.contains(is_foreign) {
                found.push((index + 1, part));
            }
            is_string = !is_string;
        }
    }
    found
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

fn missing_content(paths: &[&str]) -> Error {
    let paths: Vec<_> = paths.iter().map(|path| format!("'{path}'")).collect();
    let paths = paths.join(", ");
    let problem = format!("no such file or cooked asset (upper and lower case count): {paths}");
    Error::not_found(problem)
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
        let mut vector_images = VectorImageReader::default();
        for path in &paths {
            let is_vector_image = path.ends_with(VECTOR_IMAGE_SUFFIX);
            let is_json = Path::new(path)
                .extension()
                .is_some_and(|extension| extension == "json");
            let is_of_no_game = self.game.is_some() && path.starts_with(LOCAL_ENGINE_CONTENT);
            if !(is_json || is_vector_image) || is_read_elsewhere(path) || is_of_no_game {
                continue;
            }
            check.checked_files += 1;
            let checked = if is_vector_image {
                vector_images.read(&*self.files, path).map(drop)
            } else {
                self.check_content_file(path, &paths)
            };
            if let Err(problem) = checked {
                check.problems.push(ContentProblem {
                    path: path.clone(),
                    message: problem.message,
                });
            }
        }
        check
            .problems
            .extend(self.find_prefabs_lost_by_saves(&paths));
        if let Err(problem) = self.check_game_code(&paths, &mut check) {
            check.problems.push(ContentProblem {
                path: "the code of the game".to_owned(),
                message: problem.message,
            });
        }
        let names = self.world.resource::<InputActionNames>();
        if self.game.is_some()
            && let Some(Err(problem)) = names.map(|names| names.check(self.world.tuning()))
        {
            check.problems.push(ContentProblem {
                path: "input_bindings".to_owned(),
                message: problem.message,
            });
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

    /// Files that cannot be read are told by `check_content_file`.
    fn find_prefabs_lost_by_saves(&self, paths: &BTreeSet<String>) -> Vec<ContentProblem> {
        let of_game = |suffix| {
            let paths = paths.iter().filter(|path| path.starts_with("game://"));
            paths.filter(move |path| path.ends_with(suffix) && !is_read_elsewhere(path))
        };
        let mut in_scenes = BTreeSet::new();
        for path in of_game(SCENE_SUFFIX) {
            let Ok(scene) = read_scene(&*self.files, path) else {
                continue;
            };
            let entities = scene["entities"].elements().iter();
            in_scenes.extend(entities.map(|entity| {
                entity["components"][Prefab::NAME]
                    .str_or("path", "")
                    .to_owned()
            }));
        }
        let written: BTreeSet<&str> = SystemStage::all()
            .flat_map(|stage| self.systems.written_components(stage))
            .collect();
        let mut lost = Vec::new();
        for path in of_game(PREFAB_SUFFIX) {
            let prefab =
                PrefabTemplate::read_file(&self.world, &*self.files, &PrefabPath::from_text(path));
            let Ok(prefab) = prefab else {
                continue;
            };
            let is_in_scene = in_scenes.contains(path);
            lost.extend(
                find_what_a_save_loses(&self.world, &prefab, &written, is_in_scene).map(
                    |message| ContentProblem {
                        path: path.clone(),
                        message,
                    },
                ),
            );
        }
        lost
    }

    fn check_content_file(&self, path: &str, paths: &BTreeSet<String>) -> Result<()> {
        if let Some(scene) = scene_of_entity_file(path) {
            // It is checked with its scene.
            if !paths.contains(&scene) {
                bail!("the scene of this entity is not there: '{scene}'");
            }
            return Ok(());
        }
        let is_scene = path.ends_with(SCENE_SUFFIX);
        let root = &if is_scene {
            read_scene(&*self.files, path)?
        } else {
            self.files.read_json(path)?
        };
        let ui = &self.ui.world;
        let ends_with = |suffix| path.ends_with(suffix);
        if ends_with(PREFAB_SUFFIX) {
            check_prefab(&self.world, &*self.files, path)?;
        } else if is_scene {
            let mut trial = load_beside(&self.world, root)?;
            check_scene(&self.world, &*self.files, &trial)?;
            // Elsewhere they are cooked when the scene is played.
            let is_package =
                path.starts_with("game://") && self.files.find_loose_file(path).is_none();
            let missing = self.count_missing_far_meshes(&mut trial, path);
            if is_package && missing > 0 {
                bail!("{missing} meshes of its far view are not cooked");
            }
        } else if ends_with(".ui.json") {
            ui.check_screen(path, root, Some(&self.world))?;
            check_input_actions(root, self.world.tuning())?;
            check_screen_use(root)?;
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
            return Err(Error::not_found(problem));
        }
        self.check_paths_in(root, paths)
    }

    /// The code lies beside the content of a game that is being made; a package has none.
    fn check_game_code(&self, paths: &BTreeSet<String>, check: &mut ContentCheck) -> Result<()> {
        let content = self.files.find_mounted_folder("game");
        let game = content.and_then(Path::parent);
        let Some(game) = game.filter(|game| has_own_code(game)) else {
            return Ok(());
        };
        let source = PakSource {
            alias: "code".to_owned(),
            folder: game.to_owned(),
            skip_folders: FOLDERS_WITHOUT_GAME_CODE.map(str::to_owned).into(),
            ..PakSource::default()
        };
        for (path, file) in source.list_files()? {
            if !is_code(&path) {
                continue;
            }
            check.checked_files += 1;
            let text = read_file(&file)?;
            let path = path.trim_start_matches("code://");
            for (line, written) in find_player_texts(&String::from_utf8_lossy(&text)) {
                check.problems.push(ContentProblem {
                    path: format!("{path}:{line}"),
                    message: format!(
                        "'{written}' is written into the code; give it a key in content/localization, and let the \
                         ViewModel choose the key or fill in the args"
                    ),
                });
            }
            for root in ["engine://", "game://"] {
                for found in find_quoted_names(&text, root) {
                    if let Err(problem) = self.check_name_in_code(&found, paths) {
                        let line = found.before.split(|&letter| letter == b'\n').count();
                        check.problems.push(ContentProblem {
                            path: format!("{path}:{line}"),
                            message: problem.message,
                        });
                    }
                }
            }
        }
        Ok(())
    }

    /// What packaging refuses, before the long build. It packs all of the game's own content, so only names of the
    /// engine's must be whole.
    fn check_name_in_code(&self, found: &AssetName, paths: &BTreeSet<String>) -> Result<()> {
        let name = &found.name;
        let is_of_engine = name.starts_with("engine://");
        if !is_of_engine && (!found.is_whole_string() || name.ends_with('/')) {
            return Ok(());
        }
        if name.starts_with(EDITOR_CONTENT_PREFIX) {
            bail!("'{name}': only the Editor has the content of {EDITOR_CONTENT_PREFIX}");
        }
        if is_of_engine && !found.is_whole_string() {
            bail!(
                "'{name}' is only the start of a name, so a package would miss the asset: write whole names of engine \
                 assets"
            );
        }
        if !self.has_content(name, paths) {
            return Err(missing_content(&[name]));
        }
        if is_of_engine && !found.is_in_path_type() {
            bail!(
                "'{name}' is in a plain string, so a package would miss it: write {}",
                write_in_code(name)
            );
        }
        Ok(())
    }

    fn has_content(&self, path: &str, paths: &BTreeSet<String>) -> bool {
        let is_cooked = || {
            let cooked = self.assets.cooked_path(path);
            cooked.is_some_and(|cooked| self.files.exists(&cooked))
        };
        paths.contains(path)
            || is_cooked()
            || self.assets.cooked_model(path).is_some()
            || is_builtin_asset_path(path)
    }

    fn check_paths_in(&self, root: &Json, paths: &BTreeSet<String>) -> Result<()> {
        let mut named = BTreeSet::new();
        collect_content_paths(root, &mut named);
        let missing: Vec<_> = named
            .into_iter()
            .filter(|path| !self.has_content(path, paths))
            .collect();
        if missing.is_empty() {
            return Ok(());
        }
        Err(missing_content(&missing))
    }
}
