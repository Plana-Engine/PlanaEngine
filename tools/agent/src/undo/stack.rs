use std::mem;

use plana_core::uuid::Uuid;
use plana_runtime::runtime::Runtime;

use super::restore::Position;
use super::step::{UndoResult, UndoStep};
use crate::EditSource;

const MAX_STEPS: usize = 1000;

/// The one history that the person and the agents share, newest last.
#[derive(Default)]
pub struct UndoStack {
    open_groups: Vec<OpenGroup>,
    last_group: u64,
    steps: Vec<UndoStep>,
    undone: Vec<UndoStep>,
    has_agent_dropped_redo: bool,
}

/// The edits of one source that make one step, until the group ends.
struct OpenGroup {
    source: EditSource,
    id: u64,
    /// What no one else may edit meanwhile: entities by UUID, tunings by name, materials and effects by path.
    held: Vec<String>,
}

impl UndoStack {
    pub fn begin_group(&mut self, source: &EditSource, held: Vec<String>) -> u64 {
        self.end_group(source);
        self.last_group += 1;
        self.open_groups.push(OpenGroup {
            source: source.clone(),
            id: self.last_group,
            held,
        });
        self.last_group
    }
    pub(crate) fn end_group(&mut self, source: &EditSource) {
        self.open_groups.retain(|group| group.source != *source);
    }
    fn open_group_of(&self, source: &EditSource) -> Option<u64> {
        let open = self
            .open_groups
            .iter()
            .find(|group| group.source == *source);
        open.map(|group| group.id)
    }
    pub fn has_open_group(&self, source: &EditSource) -> bool {
        self.open_group_of(source).is_some()
    }
    pub fn is_still_recorded_by_other(&self, step: &UndoStep, source: &EditSource) -> bool {
        step.source != *source && self.open_groups.iter().any(|group| group.id == step.group)
    }
    pub(crate) fn is_held_by_other(&self, edited: &str, source: &EditSource) -> bool {
        self.open_groups
            .iter()
            .any(|group| group.source != *source && group.held.iter().any(|held| held == edited))
    }

    pub(crate) fn find_open_step(&mut self, source: &EditSource) -> Option<&mut UndoStep> {
        let group = self.open_group_of(source)?;
        self.steps.last_mut().filter(|step| step.group == group)
    }

    /// The step that the edits of the source go to now.
    pub(crate) fn open_step(&mut self, source: &EditSource, runtime: &Runtime) -> &mut UndoStep {
        self.drop_redo(source);
        let group = self
            .open_group_of(source)
            .expect("an edit is recorded only inside its source's open group");
        if !source.is_agent() {
            self.raise_open_step(source, runtime);
        }
        let goes_on = self
            .steps
            .last()
            .is_some_and(|step| step.group == group && step.is_of_open_scene(runtime));
        if !goes_on {
            self.push(UndoStep::new(source.clone(), group, runtime));
        }
        self.steps.last_mut().expect("the step that goes on")
    }

    fn push(&mut self, step: UndoStep) {
        if self.steps.len() == MAX_STEPS {
            self.steps.remove(0);
        }
        self.steps.push(step);
    }

    /// Puts the step that the source is still making on top again, over what an agent changed elsewhere meanwhile.
    /// Returns whether it is on top now.
    pub(crate) fn raise_open_step(&mut self, source: &EditSource, runtime: &Runtime) -> bool {
        let group = self.open_group_of(source);
        let place = (self.steps.iter()).rposition(|step| Some(step.group) == group);
        let Some(place) = place else {
            return false;
        };
        let (mine, later) = (&self.steps[place], &self.steps[place + 1..]);
        let is_separate = later.iter().all(|step| {
            step.source.is_agent()
                && !step.shares_target_with(mine)
                && step.scene_generation == mine.scene_generation
        });
        let is_scene_as_then = mine.scene_generation == runtime.scene_generation()
            && mine.file_revision == runtime.scene_edits().file_revision();
        let can_be_newest = later.is_empty() || is_separate && is_scene_as_then;
        if can_be_newest {
            self.steps[place..].rotate_left(1);
        }
        can_be_newest
    }

    fn drop_redo(&mut self, by: &EditSource) {
        if !self.undone.is_empty() {
            self.has_agent_dropped_redo = by.is_agent();
            self.undone.clear();
        }
    }
    pub fn has_agent_dropped_redo(&self) -> bool {
        self.has_agent_dropped_redo
    }

    pub fn steps(&self) -> &[UndoStep] {
        &self.steps
    }
    /// Those that can be made again, the next one last.
    pub fn undone(&self) -> &[UndoStep] {
        &self.undone
    }

    /// Who last edited the entity's field (its name without a component, the component without a field); `None` when
    /// that step is no longer kept.
    pub fn find_last_editor(
        &self,
        runtime: &Runtime,
        entity: Uuid,
        component: Option<&str>,
        field: Option<&str>,
    ) -> Option<&EditSource> {
        let mut steps = self.steps.iter().rev();
        steps
            .find(|step| step.is_of_open_scene(runtime) && step.changed(entity, component, field))
            .map(|step| &step.source)
    }

    pub fn has_step_of(&self, group: u64) -> bool {
        self.steps.iter().any(|step| step.group == group)
    }
    /// Another group changed something of this one's later, which reverting its steps would take back too.
    pub fn has_later_edit_over(&self, group: u64) -> bool {
        self.steps.iter().enumerate().any(|(place, mine)| {
            mine.group == group
                && self.steps[place + 1..]
                    .iter()
                    .any(|later| later.group != group && later.shares_target_with(mine))
        })
    }

    pub fn undo(&mut self, runtime: &mut Runtime) -> UndoResult {
        self.has_agent_dropped_redo = false;
        restore_newest(&mut self.steps, &mut self.undone, runtime)
    }
    pub fn redo(&mut self, runtime: &mut Runtime) -> UndoResult {
        restore_newest(&mut self.undone, &mut self.steps, runtime)
    }

    /// Takes back one step and keeps the later ones, as a new step of `by`.
    pub fn revert(&mut self, place: usize, runtime: &mut Runtime, by: &EditSource) -> UndoResult {
        let Some(step) = self.steps.get(place) else {
            return UndoResult::default();
        };
        if step.is_of_replaced_scene(runtime) {
            return UndoResult::of_problem(
                "A scene was loaded, reloaded or cleared since, so the entity and prefab changes of that edit cannot \
                 be taken back",
            );
        }
        let mut result = UndoResult::default();
        let mut inverse = step.restore(runtime, &mut result, Position::BelowOthers);
        inverse.source = by.clone();
        inverse.group = self.open_group_of(by).unwrap_or_else(|| {
            self.last_group += 1;
            self.last_group
        });
        self.drop_redo(by);
        self.push(inverse);
        result
    }
}

fn restore_newest(
    from: &mut Vec<UndoStep>,
    to: &mut Vec<UndoStep>,
    runtime: &mut Runtime,
) -> UndoResult {
    if from.last().is_some_and(|step| step.waits_for_stop(runtime)) {
        return UndoResult::of_problem(
            "The game is in another scene now; stop playing, then undo this edit",
        );
    }
    let Some(mut step) = from.pop() else {
        return UndoResult::default();
    };
    let mut result = UndoResult::default();
    if step.is_of_replaced_scene(runtime) {
        result = UndoResult::of_problem(
            "A scene was loaded, reloaded or cleared, so entity and prefab changes made before that cannot be undone",
        );
        step.forget_scene();
        for others in [&mut *from, &mut *to] {
            let kept = mem::take(others).into_iter().filter_map(|mut other| {
                if !other.is_of_open_scene(runtime) && !other.waits_for_stop(runtime) {
                    other.forget_scene();
                }
                (!other.is_empty()).then_some(other)
            });
            *others = kept.collect();
        }
    }
    if !step.is_empty() {
        to.push(step.restore(runtime, &mut result, Position::Newest));
        step.restore_scene_edits(runtime);
    }
    result
}
