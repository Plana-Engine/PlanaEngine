//! Multiplayer: packets, connections, the state that machines share, and who is in a game. Start at `session::Session`.

pub mod connection;
pub mod connections;
pub mod line;
pub mod loopback;
pub mod replicated_types;
pub mod replication;
pub mod session;
pub mod traffic;
mod transform_track;
pub mod transport;
pub mod udp;
mod wire;

pub use connection::Connection;
pub use connections::{CloseReason, ConnectionId, Connections};
pub use line::LineConditions;
pub use session::{Session, SessionConfig, SessionState};
pub use transport::{NetAddress, Transport};
