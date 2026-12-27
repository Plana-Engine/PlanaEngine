//! The Editor: a frame of docked panels around the running game. A person edits here with the same commands as an AI
//! agent (`plana_agent`).

mod commands;
mod content_kind;
pub mod context;
pub mod dialogs;
mod double_click;
pub mod editor;
mod entity_edits;
mod entity_links;
mod entity_notes;
pub mod fields;
pub mod git_checkout;
pub mod help_topics;
pub mod keymap;
pub mod layout;
mod menus;
pub mod names;
pub mod panel;
pub mod panels;
pub mod play;
mod pointer_drag;
pub mod preferences;
mod scenes;
pub mod selection;
pub mod shell;
mod shell_state;
pub mod shell_view;
pub mod shortcuts;
mod viewport;

pub use editor::{Editor, EditorOptions, RunningEditor};
