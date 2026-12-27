//! What people and agents changed, step by step, and how to take it back.

mod prefab_files;
mod restore;
mod stack;
mod step;

pub(crate) use prefab_files::list_missing_folders;
pub use stack::UndoStack;
pub use step::{UndoChange, UndoResult, UndoStep, UndoSummary};
