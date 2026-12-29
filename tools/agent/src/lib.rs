//! The commands with which people and AI agents edit and drive the engine, and the ways an agent reaches them: MCP over
//! stdio, a socket or HTTP, and JSON-RPC.

pub mod ai_chat;
pub mod asset_import;
pub mod auth;
pub mod capture_metadata;
mod claim;
pub mod command;
mod commands;
pub mod content_check;
mod cook_sidecar;
pub mod edit_source;
pub mod editor_commands;
mod engine_handle;
mod entity_links;
pub mod film_folder;
mod image_sheet;
pub mod json_rpc;
pub mod launch;
pub mod material_files;
pub mod mcp;
mod network;
pub mod own_program;
pub mod playtest;
pub mod recorder;
pub mod recording;
pub mod screenshot;
pub mod server;
pub mod test_guests;
pub mod undo;
pub mod unsaved;
mod video_writer;
pub mod world_editor;

pub use claim::{EngineClaim, HeldEngine};
pub use edit_source::EditSource;
pub use editor_commands::{EditorCommands, FrameTool};
pub use engine_handle::EngineHandle;
