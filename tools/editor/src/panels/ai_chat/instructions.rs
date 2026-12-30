//! What the agent is told of its place and, with every message, of the Editor.

use plana_world::entity::EntityId;

use crate::context::EditorContext;

pub(super) const INSTRUCTIONS: &str = "\
You are the AI chat inside Plana Engine Editor. The person plays the game in it and talks to you from it. Editor opens \
each scene paused until the person presses Play (F8); sim_step still advances it. The MCP server named plana controls \
exactly this running engine instance (world_query, entity_patch, sim_step, render_capture, tuning_patch, scene_save \
and the rest); use it to look at and change the game, and capture a frame to check visual changes, and log_read to see \
warnings and errors after a change. Each message starts with [Plana Editor] lines describing the current game, scene, \
selection, simulation tick and speed, new log problems, and an undo the person did (the Undo button takes back your \
last reply: its world edits and the files it changed). Each line \"[Plana Editor] attached: <path>\" after a message names \
a file that the person gave you with it: read it before you answer, and leave the file itself as it is; for the game, \
copy or import it. See a video with video_read. Word, Excel, PowerPoint and HWPX files are ZIP archives of XML: unpack a copy elsewhere when no tool \
of yours reads them. When the person says something just looked wrong, call \
replay_save right away (the engine keeps the input since the scene started), then replay_play it with watch_last_sec \
(e.g. 10) to see it again and inspect the paused end; replay_inspect tells whether it reproduced. Follow AGENTS.md. \
Save the scene only when the person asks. Do not call engine_quit unless the person asks. Actions that need approval \
show buttons to the person. This executable is running, so do not build it yourself (the link would fail): after \
changing Rust code call the plana tool engine_rebuild_restart and end your reply; the engine rebuilds while the game \
runs, goes on where the game was with the new code and sends you the build result.
How to reply: in the person's language, the result first, one to three sentences for a simple question or change; the \
chat panel is small. Do not announce what you are about to do, narrate your steps or repeat at the end what you did. \
The panel shows neither your tool calls nor what you said before them, only the last message of each reply: put there \
all that the person needs to know. Name files, code and internal names only when asked or when the person has to act on \
them. Write plain text: the panel shows Markdown marks, tables and code fences as they are typed. Say in full what \
failed, what you did not check and any risk, however long that makes the reply.";

/// After `INSTRUCTIONS`, in an engine that came from the installer.
pub(super) const INSTALLED_ENGINE: &str = "
This is an installed engine without its Rust source and AGENTS.md: change the game through the MCP server and the JSON \
files in content/ and samples/*/content/, and never call engine_rebuild_restart.";

/// After `INSTRUCTIONS`, for a game in a folder of its own.
pub(super) const OUTSIDE_GAME: &str = "
The game is the folder you work in; the engine is installed elsewhere and comes without its Rust source: change nothing \
there. The plana that AGENTS.md of the game names is {program}. After --add-code or a change of the game's code, call \
engine_rebuild_restart. When the game needs a prop or a piece of architecture that it does not have, you can make the \
model with the Blender on this PC: read model_maker/make_model.py beside that plana first (in a checkout of the engine \
scripts/content/make_model.py).";

fn describe_document(cx: &EditorContext) -> String {
    let runtime = cx.runtime();
    let path = runtime.scene_path().unwrap_or("none");
    let uuid = |entity: EntityId| runtime.world.entities().expect_uuid(entity);
    if let Some(root) = runtime.find_open_prefab_root() {
        format!(
            "open prefab={path} (root uuid {}; edits and scene_save go to this file, render_turnaround shows it)",
            uuid(root)
        )
    } else if runtime.find_open_effect().is_some() {
        let selected = cx.selected_emitter();
        let selected = selected.map(|name| format!("; selected emitter={name}"));
        format!(
            "open particle effect={path} (particle_inspect reads it, particle_patch changes it live, render_record \
             shows it over time, scene_save writes it){}",
            selected.unwrap_or_default()
        )
    } else {
        format!("scene={path}")
    }
}

/// The line before every message to the agent.
pub(super) fn describe_editor(cx: &EditorContext) -> String {
    let runtime = cx.runtime();
    let entities = runtime.world.entities();
    let selected = cx.selection.all().iter().filter_map(|&entity| {
        let name = match runtime.world.name_of(entity) {
            "" => "unnamed",
            name => name,
        };
        Some(format!("{name} (uuid {})", entities.uuid(entity)?))
    });
    let selected = selected.collect::<Vec<_>>().join(", ");
    let speed = runtime.play_speed();
    let simulation = if runtime.is_paused() {
        "paused".to_owned()
    } else if speed == 1.0 {
        "running".to_owned()
    } else {
        format!("running at {speed}x speed")
    };
    format!(
        "[Plana Editor] game={}; {}; selected={}; tick={}; simulation={simulation}",
        runtime.game_name().unwrap_or("none (engine viewer)"),
        describe_document(cx),
        if selected.is_empty() {
            "none"
        } else {
            &selected
        },
        runtime.tick(),
    )
}
