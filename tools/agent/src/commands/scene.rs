use log::info;
use plana_core::bail;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::shorten;
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect};
use plana_core::uuid::Uuid;
use plana_platform::disk::path_text;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::scene::edits::{EditKind, EntityEdits, SceneEditSet};
use plana_world::world::World;

use super::history::kind_of;
use super::paths::find_readable_file;
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::editor_commands::CommandOrigin;
use crate::unsaved::WorkLostBy;
use crate::world_editor::WorldEditor;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "scene_load",
            "Load a declarative .scene.json file and watch it for hot-reload; it replaces the loaded one. \
             <name>.scene.json holds the values of the whole scene, and the folder <name>.scene/ beside it one file \
             for each entity without a parent, with its children: 'Crate.entity.json'. Unsaved edits are dropped, but an agent is refused while a person has some in the Editor. path is a content path \
             such as 'engine://scenes/<name>.scene.json' or 'game://scenes/<name>.scene.json'. A prefab \
             ('game://prefabs/<name>.prefab.json') opens by itself on a preview stage (light, floor, camera) that is \
             never saved: its parts are edited with the same entity commands, entity_spawn adds a part under its \
             root, render_turnaround shows it from every side, and scene_save writes the prefab for every place that \
             uses it. A particle effect ('engine://particles/<name>.particle.json') opens the same way and plays over \
             and over: particle_patch changes it, render_record shows how it moves",
            load,
        ),
        EditorCommand::control(
            "scene_save",
            "Save the loaded scene (or open prefab) file with the changes made by entity_spawn / entity_patch since it \
             was loaded (values as they were set; positions the simulation moved are never saved). path is a content \
             path inside a writable folder such as 'game://scenes/<name>.scene.json'; without it the loaded file is \
             saved, and another path saves a copy. Edits inside a prefab instance (entity_patch shows \
             'prefab_instance') are saved into that prefab file instead, and every live instance takes them; 'prefabs' \
             lists the files with their instance counts. Uuids saves only the changes of those entities \
             (scene_changes lists them) and of the entities the file needs with them; the rest stay unsaved. Save only \
             when the user asks or at the end of a headless batch job",
            save,
        ),
        EditorCommand::query(
            "scene_changes",
            "List what scene_save would write: each new, deleted or changed entity, its changed component.field names \
             and who made each change last (person or agent; left out when that edit is no longer in edit_history)",
            list_changes,
        ),
        EditorCommand::edit(
            "scene_discard",
            "Put entities back as the scene file has them and drop their unsaved changes: changed fields go back, new \
             entities go away, deleted ones return (with what was deleted with them). scene_changes lists what can be \
             discarded; edit_undo brings the changes back. Discard the person's changes only when they ask",
            discard,
        ),
        EditorCommand::control(
            "scene_recover",
            "After the Editor crashed: open the scene it had and put back the scene, tuning, material and particle \
             edits that were not saved. They stay unsaved. Replaces the loaded scene and its unsaved edits. Fails when \
             no such edits are waiting",
            recover,
        ),
        EditorCommand::control(
            "scene_reload",
            "Restart the loaded scene: read its files from disk again and reset the simulation to the \
             file's starting state. Unsaved entity_spawn / entity_patch changes are dropped, but an agent is refused \
             while a person has some in the Editor; sim_stop goes back to the start and keeps them. Unsaved \
             changes of tunings, materials and particle effects stay. Fails when no scene file is loaded",
            reload,
        ),
        EditorCommand::control(
            "scene_new",
            "Clear all entities and switch to an empty scene",
            open_new,
        ),
        EditorCommand::control(
            "navigation_bake",
            "Bake the navigation mesh of the whole open scene, as its files have it, into cooked content, so that \
             playing it only bakes what changed since. Run sim_step first after loading a scene with NavigationSurface",
            bake_navigation,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

#[derive(Clone, Debug, Reflect)]
struct Load {
    /// Content path of the .scene.json, .prefab.json or .particle.json file
    #[field(required)]
    path: String,
}

fn load(commands: &mut EditorCommands, params: Load) -> Result<Json> {
    let path = params.path;
    find_readable_file(commands.runtime(), &path)?;
    let edits = if let CommandOrigin::PlaytestStart(initial) = commands.origin() {
        let scenes = commands.runtime().unsaved_scenes();
        if scenes.len() > 1 || scenes.iter().any(|scene| scene.path != Some(&path)) {
            commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
        }
        (!initial.is_empty()).then(|| initial.as_ref().clone())
    } else {
        commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
        None
    };
    if let Some(edits) = edits {
        let skipped = commands
            .runtime_mut()
            .open_scene_with_edits(Some(&path), edits)?;
        if !skipped.is_empty() {
            bail!(
                "{} edited entities are missing from '{path}', playtest stopped",
                skipped.len()
            );
        }
    } else {
        commands.runtime_mut().load_scene(&path)?;
    }
    let runtime = commands.runtime();
    let world = &runtime.world;
    let count = world.entities().count_with_parked();
    info!("Loaded scene '{path}' (alive={count})");
    let mut answer = json_object! {
        "loaded": true, "path": path, "scene_name": &*world.scene_name, "alive_entities": count,
    };
    let root = runtime.find_open_prefab_root();
    if let Some(root) = root.and_then(|root| world.entities().uuid(root)) {
        answer.set("prefab_root_uuid", root.to_string());
    }
    Ok(answer)
}

/// The entities that have unsaved changes, by their UUIDs.
fn read_changed_entities(edits: &SceneEditSet, uuids: &[String]) -> Result<Vec<Uuid>> {
    let read = |text: &String| {
        let uuid = Uuid::parse(text).filter(|&uuid| edits.find(uuid).is_some());
        uuid.ok_or_else(|| {
            let message =
                format!("entity '{text}' has no unsaved change; scene_changes lists those that do");
            Error::not_found(message)
        })
    };
    uuids.iter().map(read).collect()
}

fn uuid_texts(uuids: &[Uuid]) -> Vec<String> {
    uuids.iter().map(Uuid::to_string).collect()
}

#[derive(Clone, Debug, Reflect)]
struct Save {
    /// Content path inside a writable folder; left out saves the loaded scene's own file
    path: String,
    /// Save only these entities' changes; not with Path
    uuids: Vec<String>,
}

fn save(commands: &mut EditorCommands, params: Save) -> Result<Json> {
    let is_own_file = params.path.is_empty();
    if !is_own_file && !params.uuids.is_empty() {
        bail!(
            "'uuids' saves into the loaded scene file; leave out 'path', or leave out 'uuids' to save a whole copy"
        );
    }
    let runtime = commands.runtime();
    let path = if is_own_file {
        let own = runtime.scene_path();
        own.ok_or_else(|| Error::refused("no scene file is loaded; pass the 'path' to save it to"))?
            .to_owned()
    } else {
        params.path
    };
    let files = runtime.files();
    let on_disk = if is_own_file {
        files.resolve_write_path(&path)
    } else {
        files.resolve_mounted_write_path(&path)
    };
    let on_disk = on_disk.ok_or_else(|| {
        Error::refused(format!(
            "'{path}' is not inside a writable VFS mount; pass a logical path such as 'capture/<name>.png' or \
             'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)"
        ))
    })?;
    let mut picked = read_changed_entities(runtime.scene_edits(), &params.uuids)?;
    if !picked.is_empty() {
        picked = runtime.collect_with_save_dependencies(&picked)?;
    }
    let edited_count = if picked.is_empty() {
        runtime.scene_edits().len()
    } else {
        picked.len()
    };
    let saved = commands.save_scene(&path, &picked)?;
    let mut answer = json_object! { "saved": true, "path": path_text(&on_disk) };
    if commands.runtime().find_open_effect().is_some() {
        return Ok(answer);
    }
    let prefabs = saved.prefabs.iter().map(|change| {
        json_object! {
            "path": change.prefab.as_str(),
            "live_instances": change.instance_count,
            "overruled_values": change.overruled_count,
        }
    });
    answer.set("edited_entities", edited_count);
    answer.set("skipped_uuids", uuid_texts(&saved.skipped));
    answer.set("prefabs", prefabs.collect::<Vec<_>>());
    Ok(answer)
}

/// One line of what changed about an entity.
struct EditLine<'a> {
    what: String,
    component: Option<&'a str>,
    field: Option<(&'a str, &'a Json)>,
}

fn list_lines(edits: &EntityEdits) -> Vec<EditLine<'_>> {
    let whole = |what: String, component| EditLine {
        what,
        component,
        field: None,
    };
    match edits.kind {
        EditKind::Spawned => return vec![whole("new".to_owned(), None)],
        EditKind::Despawned => return vec![whole("deleted".to_owned(), None)],
        EditKind::Changed => {}
    }
    let mut lines = Vec::new();
    if edits.name.is_some() {
        lines.push(whole("Name".to_owned(), None));
    }
    for (component, fields) in &edits.changed_fields {
        if fields.is_empty() {
            lines.push(whole(component.clone(), Some(component)));
        }
        for (field, value) in fields.members() {
            lines.push(EditLine {
                what: format!("{component}.{field}"),
                component: Some(component),
                field: Some((field, value)),
            });
        }
    }
    for component in &edits.removed_components {
        lines.push(whole(format!("{component} removed"), Some(component)));
    }
    lines
}

/// As text, and only as much of it as fits in a list.
fn describe_value(value: &Json) -> String {
    const MOST_BYTES: usize = 80;
    shorten(&value.to_compact_text(), MOST_BYTES)
}

fn read_saved_field(saved: Option<&World>, uuid: Uuid, component: &str, field: &str) -> Json {
    let read = || {
        let saved = saved?;
        let entity = saved.entities().find_by_uuid(uuid)?;
        let values = saved
            .pool_by_name(component)?
            .read_json(entity, FieldFilter::Saved)?;
        values.get(field).cloned()
    };
    read().unwrap_or_default()
}

fn list_changes(commands: &EditorCommands, _: Nothing) -> Result<Json> {
    let runtime = commands.runtime();
    let world = &runtime.world;
    let saved = runtime.read_saved_scene().ok();
    let entities = runtime.scene_edits().iter().map(|(uuid, edits)| {
        let changes = list_lines(edits).into_iter().map(|line| {
            let mut change = json_object! { "what": line.what };
            let field = line.field.map(|(field, _)| field);
            let stack = commands.undo_stack();
            if let Some(editor) = stack.find_last_editor(runtime, uuid, line.component, field) {
                change.set("by", kind_of(editor));
            }
            if let (Some((field, now)), Some(component)) = (line.field, line.component) {
                let in_file = read_saved_field(saved.as_ref(), uuid, component, field);
                change.set("in_file", describe_value(&in_file));
                change.set("now", describe_value(now));
            }
            change
        });
        let changes: Vec<_> = changes.collect();
        let entity = world.entities().find_by_uuid(uuid);
        let name = entity.map(|entity| world.name_of(entity));
        let mut item = json_object! {
            "uuid": uuid.to_string(),
            "name": name.or(edits.new_name()).unwrap_or_default(),
            "state": match edits.kind {
                EditKind::Spawned => "new",
                EditKind::Despawned => "deleted",
                EditKind::Changed => "changed",
            },
            "changes": changes,
        };
        if let Some(instance) = entity.and_then(|entity| find_instance_of(world, entity)) {
            item.set("prefab", instance.prefab.as_str());
        }
        item
    });
    Ok(json_object! {
        "scene_path": runtime.scene_path(),
        "entities": entities.collect::<Vec<_>>(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct Discard {
    /// The entities, by uuid from scene_changes
    #[field(required)]
    uuids: Vec<String>,
}

fn discard(editor: &mut WorldEditor, params: Discard) -> Result<Json> {
    let picked = read_changed_entities(editor.scene_edits(), &params.uuids)?;
    let discarded = editor.discard(&picked)?;
    Ok(json_object! { "discarded_uuids": uuid_texts(&discarded) })
}

#[derive(Clone, Debug, Reflect)]
struct Recover {
    /// restore puts the edits back; discard deletes them, only when the person asks; put_off keeps them for the next
    /// start and goes on without them
    action: RecoverAction,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
enum RecoverAction {
    #[default]
    Restore,
    Discard,
    PutOff,
}

fn recover(commands: &mut EditorCommands, params: Recover) -> Result<Json> {
    match params.action {
        RecoverAction::Discard => {
            commands.kept_edits_mut().discard_leftover()?;
            Ok(json_object! { "discarded": true })
        }
        RecoverAction::PutOff => {
            commands.kept_edits_mut().put_off_leftover()?;
            Ok(json_object! { "put_off": true })
        }
        RecoverAction::Restore => commands.restore_kept_edits(),
    }
}

fn reload(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    let path = commands.runtime().scene_path().map(str::to_owned);
    let path = path.ok_or_else(|| {
        Error::refused(
            "no scene file is loaded (scene_new leaves none); use scene_load with a path",
        )
    })?;
    commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
    let discarded = commands.runtime().scene_edits().len();
    commands.runtime_mut().load_scene(&path)?;
    let world = &commands.runtime().world;
    let count = world.entities().count_with_parked();
    info!("Reloaded scene '{path}' (alive={count})");
    Ok(json_object! {
        "reloaded": true,
        "path": path,
        "scene_name": &*world.scene_name,
        "alive_entities": count,
        "discarded_edited_entities": discarded,
    })
}

fn open_new(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
    commands.runtime_mut().open_empty_scene("empty")?;
    let world = &commands.runtime().world;
    Ok(json_object! {
        "cleared": true,
        "scene_name": &*world.scene_name,
        "alive_entities": world.entities().count(),
    })
}

fn bake_navigation(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    let (path, cooked) = commands.runtime().bake_navigation()?;
    Ok(json_object! {
        "path": path,
        "tiles": cooked.tiles,
        "baked_tiles": cooked.baked,
        "size_bytes": cooked.size_bytes,
    })
}
