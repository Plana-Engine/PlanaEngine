use plana_core::string_id::StringId;
use plana_world::components::RuntimeKey;
use plana_world::world::{Request, World};
use plana_world::{NamedEnum, Reflect, Resource};

pub const DEFAULT_MULTIPLAYER_PORT: u32 = 7777;

/// Lets others join the game that runs here, once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct HostGameRequest {
    /// UDP port the others connect to; 0 = any free one
    #[field(default = DEFAULT_MULTIPLAYER_PORT, at_most = 65535.0)]
    pub port: u32,
    /// Everyone, the people at this machine included
    #[field(default = 4, range(1.0, 64.0))]
    pub max_players: u32,
}
impl Request for HostGameRequest {}

/// Joins the game another machine hosts, once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct JoinGameRequest {
    /// The host's IPv4 address, with a port when it is not 7777, e.g. 192.168.0.5:7777
    pub address: String,
}
impl Request for JoinGameRequest {}

/// Ends the connection to the other machines once the tick ends; the scene goes on without them
#[derive(Clone, Debug, Reflect)]
pub struct LeaveGameRequest {}
impl Request for LeaveGameRequest {}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum MultiplayerState {
    #[default]
    Offline,
    Hosting,
    Connecting,
    /// Let in; the host's scene is not loaded here yet.
    Loading,
    Joined,
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct Multiplayer {
    pub state: MultiplayerState,
    /// Why the last multiplayer game ended or could not start, such as "TimedOut". `None` while one runs and before
    /// the first.
    pub end_reason: Option<StringId>,
}

pub fn register_multiplayer_types(world: &mut World) {
    world.register_request::<HostGameRequest>();
    world.register_request::<JoinGameRequest>();
    world.register_request::<LeaveGameRequest>();
}
