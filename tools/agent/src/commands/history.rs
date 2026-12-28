use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_runtime::runtime::Runtime;

use crate::command::EditorCommand;
use crate::undo::{UndoResult, UndoStep};
use crate::world_editor::refused;
use crate::{EditSource, EditorCommands};

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "edit_undo",
            "Take back your newest edit: entities, tuning, material looks and prefab files go back to before it \
             (simulation progress stays). The person and agents share one history, newest first, and you can undo only \
             while your edit is the newest. Inside one AI chat reply all its edits are one step",
            undo,
        ),
        EditorCommand::control(
            "edit_redo",
            "Make the edit edit_undo took back again. A new edit drops what could be redone",
            redo,
        ),
        EditorCommand::query(
            "edit_history",
            "List the undo history of the person and agents, newest first: each step's number, who made it (person or \
             agent and its session) and what it changed (entity, component.field, value before the step and now). \
             redo_count says how many undone steps edit_redo can bring back",
            history,
        ),
        EditorCommand::control(
            "edit_revert",
            "Take back one step of edit_history however old, keeping the newer ones: what it changed goes back to \
             before it (later edits of the same fields too). It is recorded as a new edit, so edit_undo brings the \
             step back. An agent reverts only its own steps",
            revert,
        ),
    ]
}

pub(super) fn kind_of(source: &EditSource) -> &'static str {
    if source.is_agent() { "agent" } else { "person" }
}

fn describe_changes(step: &UndoStep, runtime: &Runtime) -> Json {
    let changes = step.list_changes(runtime).into_iter().map(|change| {
        json_object! {
            "target": change.target, "what": change.what, "before": change.before, "now": change.now,
        }
    });
    changes.collect::<Vec<_>>().into()
}

fn describe_result(result: &UndoResult) -> Json {
    let revived = result.revived.iter().map(ToString::to_string);
    json_object! {
        "summary": result.describe(),
        "problems": result.problems.clone(),
        "revived_uuids": revived.collect::<Vec<_>>(),
    }
}

fn check_may_take_back(commands: &EditorCommands, next: &UndoStep, action: &str) -> Result<()> {
    let source = commands.source();
    if source.is_agent() && next.source() != source {
        return Err(refused(format!(
            "the next edit to {action} is not yours; only the person can {action} it (Ctrl+Z / Ctrl+Y)"
        )));
    }
    if commands
        .undo_stack()
        .is_still_recorded_by_other(next, source)
    {
        return Err(refused(format!(
            "the newest edit is part of an AI answer that goes on; {action} it once the answer is done"
        )));
    }
    Ok(())
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

fn undo(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    let next = commands.undo_stack().steps().last();
    let next = next.ok_or_else(|| refused("there is nothing to undo"))?;
    check_may_take_back(commands, next, "undo")?;
    let by = kind_of(next.source());
    let mut undoable = next.clone();
    if undoable.is_of_replaced_scene(commands.runtime()) {
        undoable.forget_scene();
    }
    let changes = describe_changes(&undoable, commands.runtime());
    let mut answer = describe_result(&commands.undo_newest());
    answer.set("by", by);
    answer.set("changes", changes);
    Ok(answer)
}

fn redo(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    let stack = commands.undo_stack();
    let next = stack.undone().last().ok_or_else(|| {
        refused(if stack.has_agent_dropped_redo() {
            "there is nothing to redo any more: the AI made a new edit after the undo"
        } else {
            "there is nothing to redo"
        })
    })?;
    check_may_take_back(commands, next, "redo")?;
    let by = kind_of(next.source());
    let mut answer = describe_result(&commands.redo_newest());
    // The step that would make the edit again describes the opposite of it.
    let made_again = commands.undo_stack().steps().last();
    let changes = made_again.map(|step| describe_changes(step, commands.runtime()));
    answer.set("by", by);
    answer.set("changes", changes.unwrap_or_else(Json::array));
    Ok(answer)
}

fn history(commands: &EditorCommands, _: Nothing) -> Result<Json> {
    let stack = commands.undo_stack();
    let steps = stack.steps().iter().enumerate().rev().map(|(place, step)| {
        let mut entry = json_object! {
            "step": place,
            "by": kind_of(step.source()),
            "changes": describe_changes(step, commands.runtime()),
        };
        if let EditSource::Agent(session) = step.source() {
            entry.set("session", session.as_str());
        }
        entry
    });
    Ok(json_object! {
        "steps": steps.collect::<Vec<_>>(),
        "redo_count": stack.undone().len(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct Revert {
    /// The step's number from edit_history
    step: u32,
}

fn revert(commands: &mut EditorCommands, params: Revert) -> Result<Json> {
    let place = params.step as usize;
    let steps = commands.undo_stack().steps();
    let step = steps.get(place).ok_or_else(|| {
        let message = format!(
            "there is no step {place}; edit_history lists {} steps (0 is the oldest)",
            steps.len()
        );
        Error::new(ErrorCode::NotFound, message)
    })?;
    let source = commands.source().clone();
    if source.is_agent() && *step.source() != source {
        return Err(refused(
            "that step is not yours; only the person can take it back (Ctrl+Z in the Editor, newest first)",
        ));
    }
    Ok(describe_result(&commands.revert_step(place, &source)))
}
