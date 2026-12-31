//! The game that this machine hosts or has joined, and what a frame and a tick do for it.

use std::collections::BTreeSet;
use std::net::Ipv4Addr;
use std::time::{Duration, Instant};

use log::{debug, error, info, warn};
use plana_core::asset_path::{Scene, ScenePath, check_form};
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::person_id::PersonId;
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::{GameState, SceneLoadRequest};
use plana_gameplay::multiplayer::{
    HostGameRequest, JoinGameRequest, KickPlayerRequest, LeaveGameRequest, Multiplayer,
    MultiplayerState,
};
use plana_gameplay::player::{LocalPlayersRequest, Player};
use plana_net::LineConditions;
use plana_net::connections::CloseReason;
use plana_net::session::{Player as NetPlayer, Session, SessionConfig, SessionState};
use plana_net::traffic::SentTraffic;
use plana_net::transport::{NetAddress, Transport};
use plana_net::udp::UdpTransport;
use plana_world::components::Replicated;
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::world::entities::HOST_PEER;

use super::Runtime;
use crate::players::{LocalPersons, disconnect_player, find_player, join_player};
use crate::streaming::LevelChange;

pub(super) struct MultiplayerGame {
    session: Session,
    clock_sec: f64,
    /// What the players of all machines controlled after the last tick, on the host.
    controlled: BTreeSet<Uuid>,
    /// The scene that is loading is the host's.
    enters_scene_of_host: bool,
    /// Where a machine that joined goes when the game is over for it: the scene and the game state it joined from.
    home: Option<SceneLoadRequest>,
    /// When the next frame of a run without a window is due. `None` when the other machines run in the same program.
    next_frame: Option<Instant>,
}

impl MultiplayerGame {
    fn new(session: Session) -> Self {
        Self {
            session,
            clock_sec: 0.0,
            controlled: BTreeSet::new(),
            enters_scene_of_host: false,
            home: None,
            next_frame: None,
        }
    }

    fn shown_state(&self) -> MultiplayerState {
        match self.session.state() {
            SessionState::Connecting => MultiplayerState::Connecting,
            SessionState::Loading => MultiplayerState::Loading,
            SessionState::Playing if self.session.is_host() => MultiplayerState::Hosting,
            SessionState::Playing => MultiplayerState::Joined,
            SessionState::Closed => MultiplayerState::Offline,
        }
    }

    fn is_playing(&self) -> bool {
        self.session.state() == SessionState::Playing
    }

    /// Other machines play in real time, whatever the clock of this one says.
    pub fn wait_for_next_frame(&mut self, frame_sec: f64) {
        if let Some(next) = &mut self.next_frame {
            std::thread::sleep(next.saturating_duration_since(Instant::now()));
            *next = (*next + Duration::from_secs_f64(frame_sec)).max(Instant::now());
        }
    }
}

fn set_owner(world: &mut World, entity: EntityId, owner_peer: u32) {
    if let Some(shared) = world.get_mut::<Replicated>(entity) {
        shared.owner_peer = owner_peer;
    }
}

/// Whoever is in the game has a connected `Player` here, and nobody else has.
fn sync_players(world: &mut World, in_game: &[NetPlayer], persons: &LocalPersons) {
    let local_peer = world.entities().local_peer();
    for playing in in_game {
        let is_here = playing.peer == local_peer;
        let slot = is_here.then(|| persons.slot_of(playing.person)).flatten();
        let player = join_player(world, playing.person, slot);
        set_owner(world, player, playing.peer);
    }
    let is_gone = |player: &&Player| {
        player.connected && !in_game.iter().any(|there| there.person == player.person)
    };
    let gone: Vec<_> = {
        let players = world.query::<&Player>();
        let gone = players.iter().filter(is_gone);
        gone.map(|player| player.person).collect()
    };
    for person in gone {
        disconnect_player(world, person);
        if let Some(player) = find_player(world, person) {
            set_owner(world, player, HOST_PEER);
        }
    }
}

/// On the host: a player's machine steers what the player controls, for as long as they do.
fn give_controlled_to_players(
    world: &mut World,
    in_game: &[NetPlayer],
    controlled_before: &BTreeSet<Uuid>,
) -> BTreeSet<Uuid> {
    let characters: Vec<(EntityId, u32)> = {
        let players = world.query::<(&Player, &Replicated)>();
        let connected = players.iter().filter(|(player, _)| player.connected);
        connected
            .filter_map(|(player, shared)| {
                let character = world.entities().resolve(&player.controlled)?;
                Some((character, shared.owner_peer))
            })
            .collect()
    };
    let mut owners = Vec::new();
    for &(character, owner_peer) in &characters {
        let parts = world.with_descendants(&[character]).into_iter();
        owners.extend(parts.map(|part| (part, owner_peer)));
    }
    let uuid_of = |entity| world.entities().uuid(entity);
    let controlled: BTreeSet<Uuid> = owners
        .iter()
        .filter_map(|&(part, _)| uuid_of(part))
        .collect();

    let returned: Vec<EntityId> = {
        let shared = world.query::<(EntityId, &Replicated)>();
        let given = shared
            .iter()
            .filter(|(_, shared)| shared.owner_peer != HOST_PEER);
        given
            .filter(|(entity, shared)| {
                let was_let_go = uuid_of(*entity).is_some_and(|uuid| {
                    controlled_before.contains(&uuid) && !controlled.contains(&uuid)
                });
                was_let_go || !in_game.iter().any(|there| there.peer == shared.owner_peer)
            })
            .map(|(entity, _)| entity)
            .collect()
    };
    for entity in returned {
        set_owner(world, entity, HOST_PEER);
    }
    for (character, _) in characters {
        if !world.has::<Replicated>(character) {
            world.insert(character, Replicated::default());
        }
    }
    for (part, owner_peer) in owners {
        set_owner(world, part, owner_peer);
    }
    controlled
}

impl Runtime {
    /// Lets others join over UDP. Returns the port, which the system picks for 0.
    pub fn host_game(&mut self, port: u16, max_players: u32) -> Result<u16> {
        self.host_game_from(Ipv4Addr::UNSPECIFIED, port, max_players)
    }

    /// Only programs on this PC can join. Returns the port.
    pub fn host_game_on_this_pc(&mut self, max_players: u32) -> Result<u16> {
        self.host_game_from(Ipv4Addr::LOCALHOST, 0, max_players)
    }

    fn host_game_from(&mut self, from: Ipv4Addr, port: u16, max_players: u32) -> Result<u16> {
        let transport = UdpTransport::open(from, port)?;
        let port = transport.port();
        self.host_game_over(Box::new(transport), max_players)?;
        self.play_in_real_time();
        info!("Hosting a game for {max_players} players on UDP port {port}");
        Ok(port)
    }

    pub fn host_game_over(
        &mut self,
        transport: Box<dyn Transport>,
        max_players: u32,
    ) -> Result<()> {
        self.check_multiplayer_can_start()?;
        let config = self.session_config(max_players);
        let mut session = Session::host(transport, config, self.people_here());
        if let Some(scene) = self.scene.path.clone() {
            self.with_whole_level(|runtime| session.enter_scene(&mut runtime.world, &scene));
        }
        self.start_multiplayer(session);
        Ok(())
    }

    /// Joins the game at an address such as `192.168.0.5:7777`.
    pub fn join_game(&mut self, address: &str) -> Result<()> {
        let host = UdpTransport::parse_address(address)?;
        self.join_game_over(
            Box::new(UdpTransport::open(Ipv4Addr::UNSPECIFIED, 0)?),
            host,
        )?;
        self.play_in_real_time();
        Ok(())
    }

    pub fn join_game_over(
        &mut self,
        transport: Box<dyn Transport>,
        host: NetAddress,
    ) -> Result<()> {
        self.check_multiplayer_can_start()?;
        let session = Session::join(transport, host, self.session_config(0), self.people_here());
        self.start_multiplayer(session);
        let home = self.scene_path().map(|scene| SceneLoadRequest {
            path: Some(ScenePath::from_text(scene)),
            next_state: self
                .world
                .resource::<GameState>()
                .and_then(|state| state.current),
        });
        if let Some(game) = &mut self.multiplayer {
            game.home = home;
        }
        Ok(())
    }

    fn start_multiplayer(&mut self, mut session: Session) {
        session.set_line_conditions(self.line_conditions);
        self.multiplayer = Some(MultiplayerGame::new(session));
        self.publish_multiplayer_state();
    }

    pub fn line_conditions(&self) -> LineConditions {
        self.line_conditions
    }
    /// Makes the line of this machine to all others worse, now and in the games to come, to test how a game plays then.
    pub fn set_line_conditions(&mut self, conditions: LineConditions) {
        self.line_conditions = conditions;
        if let Some(game) = &mut self.multiplayer {
            game.session.set_line_conditions(conditions);
        }
    }

    /// What this machine sent to the others in the last whole second.
    pub fn sent_traffic(&self) -> Option<&SentTraffic> {
        Some(self.multiplayer.as_ref()?.session.sent_traffic())
    }

    pub fn leave_game(&mut self) {
        self.end_multiplayer(CloseReason::Left);
    }

    pub fn is_in_multiplayer_game(&self) -> bool {
        self.multiplayer.is_some()
    }

    fn check_multiplayer_can_start(&self) -> Result<()> {
        if self.replay.running().is_some() {
            return Err(Error::refused("a replay is playing; stop it first"));
        }
        if self.multiplayer.is_some() {
            return Err(Error::refused(
                "already in a multiplayer game; leave it first",
            ));
        }
        Ok(())
    }

    fn session_config(&self, max_players: u32) -> SessionConfig {
        SessionConfig {
            game_name: self.game_name().unwrap_or_default().to_owned(),
            tick_hz: self.config.tick_hz,
            max_players: max_players as usize,
        }
    }

    fn people_here(&self) -> Vec<PersonId> {
        self.local_persons.first(self.local_players).to_vec()
    }

    fn play_in_real_time(&mut self) {
        if let Some(game) = &mut self.multiplayer {
            game.next_frame = Some(Instant::now());
        }
    }

    /// What was shared goes on as a game of this machine alone. A game that is closed already keeps its reason.
    fn end_multiplayer(&mut self, reason: CloseReason) {
        let Some(mut game) = self.multiplayer.take() else {
            return;
        };
        game.session.close(reason);
        let reason = game.session.close_reason().unwrap_or(reason).name();
        let world = &mut self.world;
        world.set_local_peer(HOST_PEER);
        let shared: Vec<_> = {
            let shared = world.query::<(EntityId, &Replicated)>();
            shared.iter().map(|(entity, _)| entity).collect()
        };
        for entity in shared {
            set_owner(world, entity, HOST_PEER);
        }
        let only_here: Vec<_> = self
            .local_persons
            .first(self.local_players)
            .iter()
            .map(|&person| NetPlayer {
                person,
                peer: HOST_PEER,
            })
            .collect();
        sync_players(world, &only_here, &self.local_persons);
        world.set_resource(Multiplayer {
            state: MultiplayerState::Offline,
            end_reason: Some(StringId::new(reason)),
        });
        info!("The multiplayer game ended: {reason}");
    }

    fn end_multiplayer_and_go_home(&mut self, reason: CloseReason) {
        let home = self.multiplayer.as_mut().and_then(|game| game.home.take());
        self.end_multiplayer(reason);
        if let Some(home) = home {
            self.load_asked_scene(home);
        }
    }

    fn publish_multiplayer_state(&mut self) {
        if let Some(game) = &self.multiplayer {
            self.world.set_resource(Multiplayer {
                state: game.shown_state(),
                end_reason: None,
            });
        }
    }

    pub(super) fn receive_multiplayer(&mut self, frame_sec: f64) {
        let Some(game) = &mut self.multiplayer else {
            return;
        };
        game.clock_sec += frame_sec;
        game.session.receive(&self.world, game.clock_sec);
        if let Some(reason) = game.session.close_reason() {
            let has_left = reason == CloseReason::Left;
            self.end_multiplayer_and_go_home(reason);
            if has_left && let Some(shown) = self.world.resource_mut::<Multiplayer>() {
                shown.end_reason = Some(StringId::new("HostLeft"));
            }
            return;
        }
        if let Some(scene) = game.session.take_scene_to_load() {
            let local_peer = game.session.local_peer();
            self.publish_multiplayer_state();
            self.load_scene_of_host(&scene, local_peer);
        }
        self.publish_multiplayer_state();
    }

    fn load_scene_of_host(&mut self, scene: &str, local_peer: u32) {
        let loaded = check_form::<Scene>(scene).and_then(|()| {
            self.world.set_local_peer(local_peer);
            if let Some(game) = &mut self.multiplayer {
                game.enters_scene_of_host = true;
            }
            self.load_scene_and_keep_resources(scene)
        });
        if let Err(error) = loaded {
            let problem = error.message;
            error!("The host's scene '{scene}' does not load: {problem}");
            self.end_multiplayer(CloseReason::DifferentVersion);
        }
    }

    /// The world was just made anew from a scene.
    pub(super) fn enter_multiplayer_scene(&mut self) {
        let Some(game) = &mut self.multiplayer else {
            return;
        };
        if game.session.is_host() || std::mem::take(&mut game.enters_scene_of_host) {
            game.controlled.clear();
            let scene = self.scene.path_or_empty();
            game.session.enter_scene(&mut self.world, scene);
        } else if game.session.state() == SessionState::Playing {
            warn!(
                "Another scene than the host's was opened, so this machine leaves the multiplayer game"
            );
            self.leave_game();
        }
    }

    pub(super) fn tell_level_change(&mut self, change: &LevelChange) {
        let Some(game) = &mut self.multiplayer else {
            return;
        };
        let world = &self.world;
        let parked = change.parked.iter();
        let parked: Vec<_> = parked
            .flat_map(|unit| unit.list_with::<Replicated>(world))
            .collect();
        let back = change.back.iter();
        let back = back.flat_map(|unit| world.list_parked_with::<Replicated>(unit));
        let back: Vec<_> = back.collect();
        if !(parked.is_empty() && back.is_empty()) {
            game.session.tell_level_change(&parked, &back);
        }
    }

    pub(super) fn send_multiplayer(&mut self) {
        if let Some(game) = &mut self.multiplayer {
            game.session.send(game.clock_sec);
        }
    }

    pub(super) fn begin_multiplayer_tick(&mut self) {
        let people = self.local_persons.first(self.local_players);
        let Some(game) = self.multiplayer.as_mut().filter(|game| game.is_playing()) else {
            return;
        };
        if game.session.is_host() {
            game.session.set_people_here(people);
        }
        game.session.begin_tick(&mut self.world);
        sync_players(&mut self.world, game.session.players(), &self.local_persons);
    }

    /// What happened on other machines goes to the systems of a tick in which time passes: the others do not read.
    pub(super) fn deliver_multiplayer_messages(&mut self) {
        if let Some(game) = self.multiplayer.as_mut().filter(|game| game.is_playing()) {
            game.session.deliver_messages(&mut self.world);
        }
    }

    pub(super) fn end_multiplayer_tick(&mut self) {
        let Some(game) = self.multiplayer.as_mut().filter(|game| game.is_playing()) else {
            return;
        };
        if game.session.is_host() {
            let in_game = game.session.players();
            game.controlled =
                give_controlled_to_players(&mut self.world, in_game, &game.controlled);
        }
        game.session.end_tick(&mut self.world);
    }

    pub(super) fn do_multiplayer_requests(&mut self) {
        let leave = self.world.take_last_request::<LeaveGameRequest>();
        let host = self.world.take_last_request::<HostGameRequest>();
        let join = self.world.take_last_request::<JoinGameRequest>();
        if self.replay.running().is_some() {
            return;
        }
        if leave.is_some() {
            self.end_multiplayer_and_go_home(CloseReason::Left);
        }
        for kick in self.world.take_requests::<KickPlayerRequest>() {
            self.kick(&kick);
        }
        if let Some(HostGameRequest { port, max_players }) = host {
            let hosted = u16::try_from(port)
                .ok()
                .ok_or_else(|| Error::invalid(format!("there is no UDP port {port}")))
                .and_then(|port| self.host_game(port, max_players));
            if let Err(error) = hosted {
                error!("HostGameRequest failed: {}", error.message);
            }
        }
        if let Some(join) = join
            && let Err(error) = self.join_game(&join.address)
        {
            error!("JoinGameRequest failed: {}", error.message);
        }
    }

    fn kick(&mut self, asked: &KickPlayerRequest) {
        if !self.world.entities().is_host() {
            return;
        }
        let entity = self.world.entities().resolve(&asked.player);
        let player = entity.and_then(|entity| self.world.get::<Player>(entity));
        let person = player.map(|player| player.person);
        let game = self.multiplayer.as_mut();
        if !game
            .zip(person)
            .is_some_and(|(game, person)| game.session.kick(person))
        {
            warn!("KickPlayerRequest did nothing: it names nobody who plays on another machine");
        }
    }

    /// A rule that runs on every machine asks for these here too, but the host decides them.
    pub(super) fn drop_requests_only_the_host_may_make(&mut self) {
        if self.world.entities().is_host() {
            return;
        }
        let dropped = self.world.take_requests::<SceneLoadRequest>().len()
            + self.world.take_requests::<LocalPlayersRequest>().len();
        if dropped > 0 {
            debug!("{dropped} request(s) that only the host may make were dropped");
        }
    }

    pub fn inspect_multiplayer(&self) -> Json {
        let mut described = match &self.multiplayer {
            Some(game) => game.session.describe(),
            None => Json::object(),
        };
        let shown = self
            .world
            .resource::<Multiplayer>()
            .copied()
            .unwrap_or_default();
        described.set("game_state", shown.state.name());
        if let Some(reason) = shown.end_reason {
            described.set("end_reason", reason.text());
        }
        described
    }
}
