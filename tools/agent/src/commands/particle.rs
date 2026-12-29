use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_particles::patch::to_keyed;
use plana_particles::sections;
use plana_runtime::runtime::Runtime;

use super::paths::find_writable_file;
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::world_editor::WorldEditor;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "particle_inspect",
            "Read a particle effect as it plays now, unsaved changes included: emitters by name, their init and \
             update modules by type. include_schema adds every module, renderer and value there is, with limits, \
             meaning and the values each starts with",
            inspect,
        ),
        EditorCommand::live_edit(
            "particle_patch",
            "Change a particle effect live, everywhere it plays: the living particles stay while values change, and \
             the effect starts over when emitters, max_particles or a renderer change. Patch has the shape \
             particle_inspect returns and only what changes; a value replaces the old one whole (a curve or a random \
             range too), null removes an emitter, module or value, and a new emitter or module name is added with its \
             starting values, or as a copy with {\"copy_of\": \"flames\"}; {\"name\": \"embers\"} renames an emitter. \
             A wrong value is refused and nothing changes. Not written to the file until particle_save. scene_load of \
             the .particle.json shows the effect alone on a preview stage; render_record shows how it moves",
            patch,
        ),
        EditorCommand::live_edit(
            "particle_reset",
            "Drop an effect's unsaved particle_patch changes: it plays from its file again. edit_undo brings them back",
            reset,
        ),
        EditorCommand::control(
            "particle_save",
            "Write an effect's particle_patch changes into its .particle.json, or a copy to target_path. Refused when \
             the file changed on disk meanwhile. Save only when the user asks",
            save,
        ),
        EditorCommand::control(
            "particle_create",
            "Write a new .particle.json that starts as a copy of the finished effect that is closest to it. scene_load \
             of it shows it alone; then particle_patch removes the emitters it does not need and changes the rest",
            create,
        ),
        EditorCommand::control(
            "particle_play",
            "Start every playing effect over from its first frame. only_emitters shows just those emitters of this \
             effect until the next particle_play without it",
            play,
        ),
    ]
}

/// The asked effect, or the one open by itself.
fn pick_effect(runtime: &Runtime, asked: String) -> Result<String> {
    if !asked.is_empty() {
        return Ok(asked);
    }
    runtime
        .find_open_effect()
        .map(str::to_owned)
        .ok_or_else(|| {
            Error::invalid(
                "'path' of the .particle.json effect is required while no effect is open by itself (scene_load opens \
             one)",
            )
        })
}

#[derive(Clone, Debug, Reflect)]
struct Inspect {
    /// The .particle.json effect; empty is the one open by itself
    path: String,
    /// Also list every module, renderer and value an effect may hold, with limits and starting values
    include_schema: bool,
}

fn inspect(commands: &EditorCommands, params: Inspect) -> Result<Json> {
    let path = pick_effect(commands.runtime(), params.path)?;
    let effect = commands.runtime().read_effect(&path)?;
    let mut answer = json_object! {
        "path": path,
        "unsaved": effect.is_unsaved,
        "hidden_emitters": effect.hidden_emitters,
        "effect": to_keyed(&effect.root),
    };
    if params.include_schema {
        answer.set("schema", sections::json_schema());
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct Patch {
    /// The .particle.json effect; empty is the one open by itself
    path: String,
    /// In the shape particle_inspect returns, e.g. {"emitters": {"flames": {"spawn": {"rate_per_sec": 60}, "init":
    /// {"size": {"m": 0.5}}, "update": {"drag": null}}, "smoke": null}}
    #[field(required)]
    patch: Json,
}

fn patch(editor: &mut WorldEditor, params: Patch) -> Result<Json> {
    let path = pick_effect(editor.runtime(), params.path)?;
    editor.edit_particle_effect(&path, |runtime| runtime.patch_effect(&path, &params.patch))?;
    Ok(json_object! { "path": path, "patched": true })
}

#[derive(Clone, Debug, Reflect)]
struct Reset {
    /// The .particle.json effect; empty is the one open by itself
    path: String,
}

fn reset(editor: &mut WorldEditor, params: Reset) -> Result<Json> {
    let path = pick_effect(editor.runtime(), params.path)?;
    editor.edit_particle_effect(&path, |runtime| runtime.reset_effect(&path))?;
    Ok(json_object! { "path": path, "unsaved": false })
}

#[derive(Clone, Debug, Reflect)]
struct Save {
    /// The .particle.json effect; empty is the one open by itself
    path: String,
    /// Save a copy here instead of the effect's own file
    target_path: String,
}

fn save(commands: &mut EditorCommands, params: Save) -> Result<Json> {
    let runtime = commands.runtime_mut();
    let path = pick_effect(runtime, params.path)?;
    let target = if params.target_path.is_empty() {
        path.clone()
    } else {
        params.target_path
    };
    find_writable_file(runtime, &target)?;
    runtime.save_effect(&path, &target)?;
    Ok(json_object! { "path": target, "saved": true })
}

#[derive(Clone, Debug, Reflect)]
struct Create {
    /// The new file, such as game://particles/sparks.particle.json
    #[field(required)]
    path: String,
    /// The effect to copy, such as engine://particles/campfire.particle.json. A wrong path is answered with all there
    /// are
    #[field(required)]
    copy_of: String,
}

fn create(commands: &mut EditorCommands, params: Create) -> Result<Json> {
    let runtime = commands.runtime_mut();
    find_writable_file(runtime, &params.path)?;
    runtime.create_effect(&params.path, &params.copy_of)?;
    Ok(json_object! { "path": params.path, "created": true })
}

#[derive(Clone, Debug, Reflect)]
struct Play {
    /// The .particle.json effect; empty is the one open by itself
    path: String,
    /// Show only these emitters, to judge them alone; empty shows every one again. Never saved
    only_emitters: Vec<String>,
}

fn play(commands: &mut EditorCommands, params: Play) -> Result<Json> {
    let runtime = commands.runtime_mut();
    let path = pick_effect(runtime, params.path)?;
    let effect = runtime.read_effect(&path)?;
    let emitters = effect.root["emitters"].elements().iter();
    let names: Vec<&str> = emitters.map(|emitter| emitter.str_or("name", "")).collect();
    let shown = params.only_emitters;
    if let Some(unknown) = shown.iter().find(|name| !names.contains(&name.as_str())) {
        let message = format!("no emitter '{unknown}' in '{path}'");
        return Err(Error::new(ErrorCode::NotFound, message));
    }
    let mut hidden = Vec::new();
    if !shown.is_empty() {
        let others = names
            .iter()
            .filter(|name| !shown.iter().any(|shown| shown == *name));
        hidden.extend(others.map(|&name| name.to_owned()));
    }
    runtime.hide_emitters(&path, &hidden)?;
    runtime.restart_effects();
    Ok(json_object! { "path": path, "hidden_emitters": hidden })
}
