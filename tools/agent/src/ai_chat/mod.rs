//! The Editor's chat with an AI agent: which agents there are, how one gets onto this computer, the conversation, and
//! what the engine itself tells the agent.

pub mod agents;
pub mod attachments;
pub mod code_checkpoint;
pub mod entries;
pub mod installer;
pub mod reload_notice;
pub mod restart;
pub mod session;
mod tool_text;

pub use session::{ChatConfig, ChatSession};
