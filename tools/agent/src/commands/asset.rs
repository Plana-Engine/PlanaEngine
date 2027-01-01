use std::path::Path;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;

use crate::EditorCommands;
use crate::asset_import::{AssetImport, wait_for};
use crate::command::EditorCommand;
use crate::content_check::check_content;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "asset_import",
            "Import a file from this computer into the open game's content: copies it to target \
             (game://<folder>/<name>) and cooks it with plana_cooker to the asset key the game's build gives it: \
             models (.gltf/.glb/.vrm/.fbx), images (.png/.jpg/.jpeg/.tga/.hdr/.ies), sounds (.wav/.mp3/.flac) and \
             videos (.mp4/.mov/.webm/.mkv). A model also gets game://prefabs/<name>.prefab.json (one entity showing \
             it, playing its first clip) to place with prefab_spawn. Existing files are refused unless replace is \
             set, nothing is left behind on failure, and the new assets load at once. Returns the asset key, the \
             files written, the cook report and the prefab",
            import,
        ),
        EditorCommand::query(
            "content_check",
            "Read every JSON file of engine:// and game:// (scenes, prefabs, UI screens and styles, animation graphs, \
             behaviors, particles, sequences, sound cues, tunings, string tables, playtests) as the game would, and \
             return the wrong ones: the file, the field and the names it may have, or the engine:// and game:// paths \
             that name no file. The paths in the Rust code of the game are checked too. engine://local/ is read only \
             without a game. Run it after writing such files. The running scene does not change. Check passed, \
             which is true only when problems is empty",
            check,
        ),
        EditorCommand::control(
            "content_reload",
            "Re-read every watched file and the asset manifest on the next frame, for a change hot reload missed. The \
             scene keeps running; scene_reload restarts it",
            reload,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct Import {
    /// Absolute path of the file on this computer (.gltf/.glb/.vrm/.fbx, .png/.jpg/.jpeg/.tga/.hdr/.ies,
    /// .wav/.mp3/.flac, .mp4/.mov/.webm/.mkv). One inside the game's content is not copied
    #[field(required)]
    source_path: String,
    /// game://<folder>/<name> without an extension (folders: models; materials, ui, particles, skies or lights for
    /// images; audio or music for sounds; videos); default: the usual folder and the file name
    target: String,
    /// Overwrite the files of an earlier import; the model's prefab stays as it is
    replace: bool,
}

fn import(commands: &mut EditorCommands, params: Import) -> Result<Json> {
    let runtime = commands.runtime_mut();
    let source = Path::new(&params.source_path);
    let target = Some(params.target.as_str()).filter(|target| !target.is_empty());
    let mut import = AssetImport::start(runtime, source, target, params.replace)?;
    wait_for(|| import.try_finish(runtime))
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

fn check(commands: &EditorCommands, _: Nothing) -> Result<Json> {
    let check = check_content(commands);
    let passed = check.problems.is_empty();
    let problems = check.problems.into_iter();
    let problems = problems.map(|problem| {
        json_object! { "path": problem.path, "error": problem.message }
    });
    Ok(json_object! {
        "checked_files": check.checked_files, "passed": passed,
        "problems": problems.collect::<Vec<_>>(),
    })
}

fn reload(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    commands.runtime_mut().reload_all_files();
    Ok(json_object! { "requested": true })
}
