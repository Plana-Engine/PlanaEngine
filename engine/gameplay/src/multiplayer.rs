use plana_core::string_id::StringId;
use plana_world::components::RuntimeKey;
use plana_world::entity::EntityRef;
use plana_world::world::params::Res;
use plana_world::world::{Request, World};
use plana_world::{NamedEnum, Reflect, Resource, ViewModel};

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

/// Ends the connection to the other machines once the tick ends. The scene goes on at the host; a machine that joined
/// goes back to the scene and the game state in which it did
#[derive(Clone, Debug, Reflect)]
pub struct LeaveGameRequest {}
impl Request for LeaveGameRequest {}

/// Sends the machine of a player out of the game once the tick ends; its people cannot join this game again. Only the
/// host may
#[derive(Clone, Debug, Reflect)]
pub struct KickPlayerRequest {
    /// An entity with a Player
    pub player: EntityRef,
}
impl Request for KickPlayerRequest {}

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
    /// Why the last multiplayer game ended or could not start, such as "HostLeft", "TimedOut" or "Kicked". `None`
    /// while one runs and before the first.
    pub end_reason: Option<StringId>,
}

/// What a title or lobby shows of the connection
#[derive(Clone, Debug, Reflect, ViewModel)]
pub struct MultiplayerViewModel {
    /// Offline, Hosting, Connecting, Loading or Joined
    pub state: StringId,
    /// Why the last multiplayer game ended, such as HostLeft, TimedOut, Kicked or Full; empty before the first
    pub end_reason: StringId,
}
fn multiplayer_view_model(multiplayer: Option<Res<Multiplayer>>) -> MultiplayerViewModel {
    let shown = multiplayer.map_or_else(Multiplayer::default, |multiplayer| *multiplayer);
    MultiplayerViewModel {
        state: StringId::new(shown.state.name()),
        end_reason: shown.end_reason.unwrap_or_default(),
    }
}

pub fn register_multiplayer_types(world: &mut World) {
    world.register_view_model(multiplayer_view_model);
    world.register_request::<KickPlayerRequest>();
    world.register_request::<HostGameRequest>();
    world.register_request::<JoinGameRequest>();
    world.register_request::<LeaveGameRequest>();
}
