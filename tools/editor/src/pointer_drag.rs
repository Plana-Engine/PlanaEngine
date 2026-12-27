//! A drag of the pointer that edits, such as of a slider or a handle in the 3D Viewport.

use std::collections::BTreeMap;

use plana_agent::EditSource;
use plana_core::json::Json;
use plana_core::uuid::Uuid;

use crate::context::EditorContext;

#[derive(Default)]
pub struct PointerDrag {
    undo_group: Option<u64>,
    is_cancelled: bool,
    /// What the dragged value was on each entity that the drag edits.
    pub(crate) starts: BTreeMap<Uuid, Json>,
}

impl PointerDrag {
    /// Until the pointer is let go.
    pub fn is_going(&self) -> bool {
        self.undo_group.is_some()
    }
    /// The person took the drag back, so the pointer does nothing until it is let go.
    pub fn is_cancelled(&self) -> bool {
        self.is_cancelled
    }
}

impl EditorContext<'_> {
    /// Every edit until the pointer is let go is one undo step, and no agent changes what is in `held`: entities by
    /// UUID, tunings by name, materials and particle effects by path.
    pub fn begin_pointer_drag(&mut self, held: Vec<String>) {
        if !self.drag.is_going() {
            let group = self.commands.begin_undo_group(&EditSource::Person, held);
            self.drag.undo_group = Some(group);
        }
    }
    fn end_undo_group_of_drag(&mut self) {
        self.drag.starts.clear();
        if self.drag.undo_group.take().is_some() {
            self.commands.end_undo_group(&EditSource::Person);
        }
    }
    /// The pointer was let go.
    pub(crate) fn end_pointer_drag(&mut self) {
        self.end_undo_group_of_drag();
        self.drag.is_cancelled = false;
    }
    /// Returns whether the drag changed anything that an undo takes back.
    pub(crate) fn cancel_pointer_drag(&mut self) -> bool {
        let group = self.drag.undo_group;
        let has_edits = group.is_some_and(|group| self.commands.undo_stack().has_step_of(group));
        self.end_undo_group_of_drag();
        self.drag.is_cancelled = true;
        has_edits
    }
}
