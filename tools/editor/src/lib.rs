//! The Editor: a frame of docked panels around the running game. A person edits here with the same commands as an AI
//! agent (`plana_agent`).

mod commands;
mod content_kind;
pub mod context;
pub mod dialogs;
mod double_click;
pub mod editor;
mod entity_edits;
pub mod fields;
pub mod git_checkout;
pub mod gizmo;
pub mod keymap;
pub mod layout;
mod menus;
pub mod names;
pub mod panel;
pub mod panels;
pub mod picking;
pub mod play;
mod pointer_drag;
pub mod preferences;
mod scenes;
pub mod selection;
mod shape_painter;
pub mod shell;
mod shell_state;
pub mod shell_view;
pub mod shortcuts;
pub mod viewport;
pub mod viewport_view;

pub use editor::{Editor, EditorOptions, RunningEditor};
pub use play::PlayState;
