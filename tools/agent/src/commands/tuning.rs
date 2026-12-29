use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_world::tuning_file::inspect_tuning;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::world_editor::WorldEditor;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::live_edit(
            "tuning_patch",
            "Patch fields of a registered engine or game tuning domain without restart: patch holds fields only \
             (world_query include_resources shows them). Live only: tuning_save writes the domain to its tuning file \
             to keep a change",
            patch,
        ),
        EditorCommand::live_edit(
            "tuning_reset",
            "Drop a tuning domain's unsaved tuning_patch changes: it goes back to what its tuning file says. \
             edit_undo brings them back",
            reset,
        ),
        EditorCommand::control(
            "tuning_save",
            "Write a tuning domain's live values to its tuning file, which keeps what tuning_patch changed. Save only \
             when the user asks",
            save,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct Patch {
    /// Tuning domain, e.g. render (tone mapper, anti-aliasing, visualization mode)
    #[field(required)]
    domain: String,
    /// Fields to change, e.g. {"tone_mapper": "Aces"}
    #[field(required)]
    patch: Json,
}

fn patch(editor: &mut WorldEditor, params: Patch) -> Result<Json> {
    editor.patch_tuning(&params.domain, &params.patch)?;
    Ok(inspect_tuning(editor.world(), &params.domain))
}

#[derive(Clone, Debug, Reflect)]
struct Domain {
    /// Tuning domain, as in tuning_patch
    #[field(required)]
    domain: String,
}

fn reset(editor: &mut WorldEditor, params: Domain) -> Result<Json> {
    editor.reset_tuning(&params.domain)?;
    Ok(inspect_tuning(editor.world(), &params.domain))
}

fn save(commands: &mut EditorCommands, params: Domain) -> Result<Json> {
    let path = commands.runtime_mut().save_tuning(&params.domain)?;
    Ok(json_object! { "domain": params.domain, "path": path })
}
