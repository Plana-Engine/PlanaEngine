//! The Editor: a frame of docked panels around the running game. A person edits here with the same commands as an AI
//! agent (`plana_agent`).

pub mod color;
mod commands;
mod component_rows;
mod content_kind;
pub mod context;
pub mod dialogs;
mod double_click;
pub mod editor;
mod entity_edits;
mod entity_links;
mod entity_notes;
pub mod fields;
pub mod file_windows;
pub mod git_checkout;
pub mod gizmo;
pub mod help_topics;
mod humanoid_bones;
pub mod input_keys;
pub mod keymap;
pub mod layout;
pub mod life_keys;
mod material_rows;
mod menus;
pub mod names;
pub mod panel;
pub mod panels;
pub mod picking;
pub mod play;
mod pointer_drag;
pub mod preferences;
pub mod rebuild;
mod scenes;
pub mod selection;
mod shape_painter;
pub mod shell;
mod shell_state;
pub mod shell_view;
pub mod shortcuts;
mod value_drawings;
pub mod viewport;
pub mod viewport_view;

pub use editor::{Editor, EditorOptions, RunningEditor};
pub use panels::ChatOptions;
pub use play::PlayState;
