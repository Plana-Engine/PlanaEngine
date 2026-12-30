//! One multiplayer game as one machine sees it.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::json::Json;
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_core::{NamedEnum, json_object};
use plana_world::components::NET_WRITE;
use plana_world::world::World;
use plana_world::world::entities::HOST_PEER;

use crate::connections::{
    CloseReason, ConnectionEvent, ConnectionId, Connections, ConnectionsConfig,
};
use crate::line::LineConditions;
use crate::replicated_types::ReplicatedTypes;
use crate::replication::{WorldReplication, find_missing, list_replicated};
use crate::traffic::SentTraffic;
use crate::transport::{NetAddress, Transport};
use crate::wire;

/// Raise it when the messages below change.
const SESSION_VERSION: u64 = 3;

const TICKS_PER_STATE: u64 = 2;
const HELLO_TIMEOUT_SEC: f64 = 10.0;
const MAX_PEOPLE_PER_MACHINE: usize = 4;
const MAX_PLAYERS_IN_GAME: u64 = 64;
const UUID_BITS: usize = 128;

/// Someone who is in the game now. `peer` is the machine they play on.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Player {
    pub person: PersonId,
    pub peer: u32,
}

#[derive(Clone, Debug)]
pub struct SessionConfig {
    /// Both machines must run the same game with the same rate.
    pub game_name: String,
    pub tick_hz: u32,
    /// Everyone, the people at the host included.
    pub max_players: usize,
}

impl Default for SessionConfig {
    fn default() -> Self {
        Self {
            game_name: String::new(),
            tick_hz: 60,
            max_players: 4,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum SessionState {
    Connecting,
    /// The host's scene is not loaded here yet.
    Loading,
    Playing,
    Closed,
}

#[derive(Clone, Copy, PartialEq, Eq, NamedEnum)]
enum MessageKind {
    /// To the host: which game, and who plays.
    Hello,
    /// The guest's peer number.
    Welcome,
    Players,
    Scene,
    /// To the host: the scene is loaded, with these entities.
    Ready,
    /// To the host: which entities this machine took out of its world, as nobody here is near them, and which are back.
    Level,
    /// Of the entities that are in the world of a guest, those that the host no longer has.
    Missing,
    /// The messages of a tick that all machines read.
    TickMessages,
}

/// Another machine, as the host knows it.
#[derive(Default)]
struct Guest {
    /// `None` until the machine has said who plays there.
    peer: Option<u32>,
    people: Vec<PersonId>,
    opened_sec: f64,
    in_scene: bool,
}

struct HostRole {
    guests: BTreeMap<ConnectionId, Guest>,
    next_peer: u32,
    kicked: BTreeSet<PersonId>,
}

struct GuestRole {
    host: ConnectionId,
    /// `None` until the host has let this machine in.
    peer: Option<u32>,
    scene_is_new: bool,
    missing_at_host: Vec<Uuid>,
}

enum Role {
    Host(HostRole),
    Guest(GuestRole),
}

/// The scene that the host plays.
struct HostScene {
    /// Counts the scenes of the session from 1.
    serial: u32,
    path: String,
}

impl HostScene {
    fn message(&self) -> BitWriter {
        let mut message = wire::begin(MessageKind::Scene);
        message.write_unsigned(self.serial.into());
        message.write_text(&self.path);
        message
    }
}

/// Who is in the game, which scene everyone plays and what the machines tell each other every tick. The host makes a
/// peer number for each machine that joins; one that comes back gets a new one, but its people keep their ids.
///
/// Each frame: `receive`, then the ticks, then `send`. Around each tick: `begin_tick` and `end_tick`. It runs on in
/// frames without a tick, so a machine that loads a level stays connected.
pub struct Session {
    config: SessionConfig,
    connections: Connections,
    role: Role,
    /// Set once it is closed.
    close_reason: Option<CloseReason>,

    people_here: Vec<PersonId>,
    players: Vec<Player>,

    scene: Option<HostScene>,
    /// `None` while the scene is not loaded here.
    replication: Option<WorldReplication>,
    tick_count: u64,
    /// Of the last whole second.
    sent_traffic: SentTraffic,
    /// By all connections until that second ended.
    sent_bytes_before: u64,
}

impl Session {
    /// `people_here` are the persons at this machine, nobody on a server.
    pub fn host(
        transport: Box<dyn Transport>,
        config: SessionConfig,
        people_here: Vec<PersonId>,
    ) -> Self {
        // One more than can play, for someone who comes back before the host noticed that they were gone.
        let connections = Connections::new(
            transport,
            ConnectionsConfig {
                max_incoming: config.max_players,
                ..ConnectionsConfig::default()
            },
        );
        let role = Role::Host(HostRole {
            guests: BTreeMap::new(),
            next_peer: HOST_PEER + 1,
            kicked: BTreeSet::new(),
        });
        let mut session = Self::new(config, connections, role, people_here);
        session.update_players();
        session
    }

    pub fn join(
        transport: Box<dyn Transport>,
        host: NetAddress,
        config: SessionConfig,
        people_here: Vec<PersonId>,
    ) -> Self {
        let mut connections = Connections::new(transport, ConnectionsConfig::default());
        let role = Role::Guest(GuestRole {
            host: connections.connect(host),
            peer: None,
            scene_is_new: false,
            missing_at_host: Vec::new(),
        });
        Self::new(config, connections, role, people_here)
    }

    fn new(
        config: SessionConfig,
        connections: Connections,
        role: Role,
        people_here: Vec<PersonId>,
    ) -> Self {
        assert!(
            matches!(role, Role::Host(_)) && people_here.is_empty()
                || can_play_at_one_machine(&people_here),
            "{} persons at one machine",
            people_here.len()
        );
        Self {
            config,
            connections,
            role,
            close_reason: None,
            people_here,
            players: Vec::new(),
            scene: None,
            replication: None,
            tick_count: 0,
            sent_traffic: SentTraffic::default(),
            sent_bytes_before: 0,
        }
    }

    pub fn is_host(&self) -> bool {
        matches!(self.role, Role::Host(_))
    }
    pub fn state(&self) -> SessionState {
        if self.close_reason.is_some() {
            return SessionState::Closed;
        }
        match &self.role {
            Role::Guest(guest) if guest.peer.is_none() => SessionState::Connecting,
            Role::Guest(_) if self.replication.is_none() => SessionState::Loading,
            Role::Host(_) | Role::Guest(_) => SessionState::Playing,
        }
    }
    /// Once it is closed.
    pub fn close_reason(&self) -> Option<CloseReason> {
        self.close_reason
    }
    /// `HOST_PEER` as well on a machine that the host has not let in yet.
    pub fn local_peer(&self) -> u32 {
        match &self.role {
            Role::Host(_) => HOST_PEER,
            Role::Guest(guest) => guest.peer.unwrap_or(HOST_PEER),
        }
    }
    pub fn players(&self) -> &[Player] {
        &self.players
    }

    /// Only on the host.
    pub fn set_people_here(&mut self, people: &[PersonId]) {
        if self.people_here != people {
            self.people_here = people.to_vec();
            self.update_players();
        }
    }

    /// Only on the host. Closes the machine of the person, and lets its people in no more. False when they play on no other machine.
    pub fn kick(&mut self, person: PersonId) -> bool {
        let Role::Host(host) = &mut self.role else {
            return false;
        };
        let mut guests = host.guests.iter();
        let found = guests.find(|(_, guest)| guest.people.contains(&person));
        let Some((&connection, guest)) = found else {
            return false;
        };
        host.kicked.extend(&guest.people);
        self.drop_connection(connection, CloseReason::Kicked);
        true
    }

    pub fn line_conditions(&self) -> LineConditions {
        self.connections.line_conditions()
    }
    /// Makes the line of this machine to all others worse, to test a game.
    pub fn set_line_conditions(&mut self, conditions: LineConditions) {
        self.connections.set_line_conditions(conditions);
    }

    pub fn close(&mut self, reason: CloseReason) {
        if self.close_reason.is_some() {
            return;
        }
        self.connections.close_all(reason);
        if let Role::Host(host) = &mut self.role {
            host.guests.clear();
        }
        self.players.clear();
        self.replication = None;
        self.close_reason = Some(reason);
    }

    // What arrives

    pub fn receive(&mut self, world: &World, now_sec: f64) {
        if self.close_reason.is_some() {
            return;
        }
        self.connections.receive(now_sec);
        self.take_events(world, now_sec);
        self.take_messages(world);
        self.take_states();
        self.drop_silent_guests(now_sec);
    }

    fn take_events(&mut self, world: &World, now_sec: f64) {
        for event in self.connections.take_events() {
            match (&mut self.role, event) {
                (Role::Host(host), ConnectionEvent::Opened(connection)) => {
                    let guest = Guest {
                        opened_sec: now_sec,
                        ..Guest::default()
                    };
                    host.guests.insert(connection, guest);
                }
                (Role::Host(_), ConnectionEvent::Closed(connection, _)) => {
                    self.forget_guest(connection);
                }
                (Role::Guest(_), ConnectionEvent::Opened(connection)) => {
                    self.send_hello(world, connection);
                }
                (Role::Guest(_), ConnectionEvent::Closed(_, reason)) => {
                    self.close(reason);
                    return;
                }
            }
        }
    }

    fn take_messages(&mut self, world: &World) {
        for from in self.connections.list() {
            // Taking a message can close this connection or another one.
            while let Some(message) = self
                .connections
                .get_mut(from)
                .and_then(super::connection::Connection::take_message)
            {
                if self.take_message(world, from, &message).is_none() {
                    self.drop_connection(from, CloseReason::BrokenData);
                }
            }
        }
    }

    /// `None` for a message that makes no sense.
    fn take_message(&mut self, world: &World, from: ConnectionId, message: &[u8]) -> Option<()> {
        let mut reader = BitReader::new(message);
        match (wire::read_kind(&mut reader)?, self.is_host()) {
            (MessageKind::Hello, true) => self.take_hello(world, from, &mut reader),
            (MessageKind::Ready, true) => self.take_ready(world, from, &mut reader),
            (MessageKind::Level, true) => self.take_level(world, from, &mut reader),
            (MessageKind::Welcome, false) => self.take_welcome(&mut reader),
            (MessageKind::Players, false) => self.take_players(&mut reader),
            (MessageKind::Scene, false) => self.take_scene(&mut reader),
            (MessageKind::Missing, false) => self.take_missing(&mut reader),
            (MessageKind::TickMessages, _) => self.take_tick_messages(from, &mut reader),
            _ => None,
        }
    }

    fn take_hello(
        &mut self,
        world: &World,
        from: ConnectionId,
        reader: &mut BitReader,
    ) -> Option<()> {
        let version = reader.read_bits(64)?;
        let game_name = String::unpack(reader, 0.0)?;
        let tick_hz = reader.read_unsigned()?;
        let people: Vec<_> = read_uuids(reader)?.into_iter().map(PersonId).collect();
        let Role::Host(host) = &self.role else {
            return None;
        };
        if host.guests.get(&from)?.peer.is_some() || !can_play_at_one_machine(&people) {
            return None;
        }
        let refusal = if host.kicked.iter().any(|person| people.contains(person)) {
            Some(CloseReason::Kicked)
        } else if game_name != self.config.game_name {
            Some(CloseReason::DifferentGame)
        } else if version != make_version(world) || tick_hz != u64::from(self.config.tick_hz) {
            Some(CloseReason::DifferentVersion)
        } else if self
            .people_here
            .iter()
            .any(|person| people.contains(person))
        {
            Some(CloseReason::SamePerson)
        } else {
            None
        };
        if let Some(reason) = refusal {
            self.drop_connection(from, reason);
            return Some(());
        }
        // Someone who comes back before the host noticed that they were gone.
        let outdated: Vec<_> = host
            .guests
            .iter()
            .filter(|(_, known)| known.people.iter().any(|person| people.contains(person)))
            .map(|(&connection, _)| connection)
            .collect();
        for connection in outdated {
            self.drop_connection(connection, CloseReason::SamePerson);
        }
        if self.players.len() + people.len() > self.config.max_players {
            self.drop_connection(from, CloseReason::Full);
            return Some(());
        }
        let Role::Host(host) = &mut self.role else {
            return None;
        };
        let peer = host.next_peer;
        host.next_peer += 1;
        let guest = host.guests.get_mut(&from)?;
        let count = people.len();
        guest.peer = Some(peer);
        guest.people = people;
        let mut welcome = wire::begin(MessageKind::Welcome);
        welcome.write_unsigned(peer.into());
        send_message(&mut self.connections, from, &welcome);
        self.update_players();
        if let Some(scene) = &self.scene {
            send_message(&mut self.connections, from, &scene.message());
        }
        log::info!("Peer {peer} joined with {count} player(s)");
        Some(())
    }

    fn take_ready(
        &mut self,
        world: &World,
        from: ConnectionId,
        reader: &mut BitReader,
    ) -> Option<()> {
        let serial = reader.read_unsigned()?;
        let entities = read_uuids(reader)?;
        let current = self.scene_serial();
        let Role::Host(host) = &mut self.role else {
            return None;
        };
        let guest = host.guests.get_mut(&from)?;
        let peer = guest.peer?;
        if serial != current {
            // The next scene is already on its way to it.
            return (serial < current).then_some(());
        }
        if guest.in_scene {
            return None;
        }
        self.replication.as_mut()?.add_peer(peer);
        guest.in_scene = true;
        self.send_missing(world, from, &entities);
        Some(())
    }

    fn take_level(
        &mut self,
        world: &World,
        from: ConnectionId,
        reader: &mut BitReader,
    ) -> Option<()> {
        let serial = reader.read_unsigned()?;
        let parked = read_uuids(reader)?;
        let back = read_uuids(reader)?;
        let current = self.scene_serial();
        if serial != current {
            return (serial < current).then_some(());
        }
        let peer = self.peer_of(from)?;
        self.replication
            .as_mut()?
            .note_level_of(peer, &parked, &back);
        self.send_missing(world, from, &back);
        Some(())
    }

    fn send_missing(&mut self, world: &World, to: ConnectionId, entities: &[Uuid]) {
        let mut missing = wire::begin(MessageKind::Missing);
        missing.write_unsigned(self.scene_serial());
        write_uuids(&mut missing, &find_missing(world, entities));
        send_message(&mut self.connections, to, &missing);
    }

    fn take_welcome(&mut self, reader: &mut BitReader) -> Option<()> {
        let peer = u32::unpack(reader, 0.0)?;
        let Role::Guest(guest) = &mut self.role else {
            return None;
        };
        if peer == HOST_PEER || guest.peer.is_some() {
            return None;
        }
        guest.peer = Some(peer);
        Some(())
    }

    fn take_players(&mut self, reader: &mut BitReader) -> Option<()> {
        let count = reader.read_unsigned_to(MAX_PLAYERS_IN_GAME)?;
        let players: Vec<_> = (0..count)
            .map(|_| {
                Some(Player {
                    person: PersonId(Uuid::unpack(reader, 0.0)?),
                    peer: u32::unpack(reader, 0.0)?,
                })
            })
            .collect::<Option<_>>()?;
        let people = players.iter().map(|player| player.person).collect();
        if !has_everyone_once(people) {
            return None;
        }
        self.players = players;
        Some(())
    }

    fn take_scene(&mut self, reader: &mut BitReader) -> Option<()> {
        let serial = u32::unpack(reader, 0.0)?;
        let path = String::unpack(reader, 0.0)?;
        let current = self.scene_serial();
        let Role::Guest(guest) = &mut self.role else {
            return None;
        };
        if guest.peer.is_none() || u64::from(serial) <= current {
            return None;
        }
        guest.scene_is_new = true;
        guest.missing_at_host.clear();
        self.scene = Some(HostScene { serial, path });
        self.replication = None;
        Some(())
    }

    fn take_missing(&mut self, reader: &mut BitReader) -> Option<()> {
        let serial = reader.read_unsigned()?;
        let entities = read_uuids(reader)?;
        let current = self.scene_serial();
        if let Role::Guest(guest) = &mut self.role
            && serial == current
        {
            guest.missing_at_host.extend(entities);
        }
        Some(())
    }

    fn peer_of(&self, connection: ConnectionId) -> Option<u32> {
        match &self.role {
            Role::Host(host) => host.guests.get(&connection)?.peer,
            Role::Guest(_) => Some(HOST_PEER),
        }
    }

    fn take_tick_messages(&mut self, from: ConnectionId, reader: &mut BitReader) -> Option<()> {
        let serial = reader.read_unsigned()?;
        let current = self.scene_serial();
        if serial != current {
            return (serial < current).then_some(());
        }
        let peer = self.peer_of(from)?;
        self.replication.as_mut()?.receive_messages(peer, reader)
    }

    fn take_states(&mut self) {
        for from in self.connections.list() {
            let peer = self.peer_of(from);
            let Some(connection) = self.connections.get_mut(from) else {
                continue;
            };
            let deliveries = connection.take_state_deliveries();
            let states = connection.take_states();
            let (Some(replication), Some(peer)) = (&mut self.replication, peer) else {
                continue;
            };
            for delivery in deliveries {
                replication.note_delivery(peer, delivery);
            }
            let understood = states
                .iter()
                .try_for_each(|state| replication.receive(peer, state));
            if understood.is_none() {
                self.drop_connection(from, CloseReason::BrokenData);
            }
        }
    }

    fn drop_silent_guests(&mut self, now_sec: f64) {
        let Role::Host(host) = &self.role else {
            return;
        };
        let silent: Vec<_> = host
            .guests
            .iter()
            .filter(|(_, guest)| {
                guest.peer.is_none() && now_sec - guest.opened_sec > HELLO_TIMEOUT_SEC
            })
            .map(|(&connection, _)| connection)
            .collect();
        for connection in silent {
            self.drop_connection(connection, CloseReason::TimedOut);
        }
    }

    fn drop_connection(&mut self, connection: ConnectionId, reason: CloseReason) {
        if self.is_host() {
            self.connections.close(connection, reason);
            self.forget_guest(connection);
        } else {
            self.close(reason);
        }
    }

    fn forget_guest(&mut self, connection: ConnectionId) {
        let Role::Host(host) = &mut self.role else {
            return;
        };
        let guest = host.guests.remove(&connection);
        let Some(peer) = guest.and_then(|guest| guest.peer) else {
            return;
        };
        if let Some(replication) = &mut self.replication {
            replication.remove_peer(peer);
        }
        self.update_players();
        log::info!("Peer {peer} left");
    }

    // What is sent

    pub fn send(&mut self, now_sec: f64) {
        if self.close_reason.is_none() {
            self.connections.send(now_sec);
        }
    }

    fn send_hello(&mut self, world: &World, host: ConnectionId) {
        let mut hello = wire::begin(MessageKind::Hello);
        hello.write_bits(make_version(world), 64);
        hello.write_text(&self.config.game_name);
        hello.write_unsigned(self.config.tick_hz.into());
        let people: Vec<_> = self.people_here.iter().map(|person| person.0).collect();
        write_uuids(&mut hello, &people);
        send_message(&mut self.connections, host, &hello);
    }

    /// Lists everyone anew and tells the guests.
    fn update_players(&mut self) {
        let Role::Host(host) = &self.role else {
            return;
        };
        let guests = host
            .guests
            .iter()
            .filter_map(|(&connection, guest)| Some((connection, guest.peer?, &guest.people)));
        let here = self.people_here.iter().map(|&person| Player {
            person,
            peer: HOST_PEER,
        });
        let away = guests.clone().flat_map(|(_, peer, people)| {
            people.iter().map(move |&person| Player { person, peer })
        });
        self.players = here.chain(away).collect();

        let mut message = wire::begin(MessageKind::Players);
        message.write_unsigned(self.players.len() as u64);
        for player in &self.players {
            player.person.0.pack(&mut message, 0.0);
            message.write_unsigned(player.peer.into());
        }
        for (connection, ..) in guests {
            send_message(&mut self.connections, connection, &message);
        }
    }

    // The scene and its ticks

    /// 0 before the first scene.
    fn scene_serial(&self) -> u64 {
        self.scene.as_ref().map_or(0, |scene| scene.serial.into())
    }

    /// On a machine that joined: the scene that the host plays, once for each time it has to be loaded. Load it with
    /// `World::set_local_peer(local_peer())`, then call `enter_scene`.
    pub fn take_scene_to_load(&mut self) -> Option<String> {
        let Role::Guest(guest) = &mut self.role else {
            return None;
        };
        let scene = self.scene.as_ref()?;
        std::mem::take(&mut guest.scene_is_new).then(|| scene.path.clone())
    }

    /// Everything in the world was replaced, by this scene. The host's call makes the others load it.
    pub fn enter_scene(&mut self, world: &mut World, path: &str) {
        if self.close_reason.is_some() {
            return;
        }
        world.share_all_with_peers(&NET_WRITE);
        if self.is_host() {
            self.scene = Some(HostScene {
                serial: self.scene.as_ref().map_or(1, |scene| scene.serial + 1),
                path: path.to_owned(),
            });
        }
        let Some(scene) = &self.scene else {
            return;
        };
        let mut replication = WorldReplication::new(world, scene.serial);
        match &mut self.role {
            Role::Host(host) => {
                for (&connection, guest) in &mut host.guests {
                    guest.in_scene = false;
                    if guest.peer.is_some() {
                        send_message(&mut self.connections, connection, &scene.message());
                    }
                }
            }
            Role::Guest(guest) => {
                replication.add_peer(HOST_PEER);
                let mut ready = wire::begin(MessageKind::Ready);
                ready.write_unsigned(scene.serial.into());
                write_uuids(&mut ready, &list_replicated(world));
                send_message(&mut self.connections, guest.host, &ready);
            }
        }
        self.replication = Some(replication);
    }

    /// On a machine that joined: which shared entities went out of its world, as nobody here is near them, and which
    /// came back. The host tells it only of what is in its world.
    pub fn tell_level_change(&mut self, parked: &[Uuid], back: &[Uuid]) {
        if let (Role::Guest(guest), Some(scene), Some(_)) =
            (&self.role, &self.scene, &self.replication)
        {
            let mut message = wire::begin(MessageKind::Level);
            message.write_unsigned(scene.serial.into());
            write_uuids(&mut message, parked);
            write_uuids(&mut message, back);
            send_message(&mut self.connections, guest.host, &message);
        }
    }

    pub fn begin_tick(&mut self, world: &mut World) {
        if let Role::Guest(guest) = &mut self.role {
            for id in guest.missing_at_host.drain(..) {
                if let Some(entity) = world.entities().find_by_uuid(id) {
                    world.despawn(entity);
                    if let Some(replication) = &mut self.replication {
                        replication.forget_received(id);
                    }
                }
            }
        }
        if let Some(replication) = &mut self.replication {
            replication.apply_received(world);
        }
    }

    /// In a tick in which time passes, before its systems and after the messages of the last one were cleared.
    pub fn deliver_messages(&mut self, world: &mut World) {
        let Some(replication) = &mut self.replication else {
            return;
        };
        let broken = replication.deliver_messages(world);
        for connection in self.connections.list() {
            if self
                .peer_of(connection)
                .is_some_and(|peer| broken.contains(&peer))
            {
                self.drop_connection(connection, CloseReason::BrokenData);
            }
        }
    }

    pub fn end_tick(&mut self, world: &mut World) {
        self.tick_count += 1;
        if self.tick_count.is_multiple_of(self.config.tick_hz.into()) {
            self.sum_up_traffic();
        }
        let Some(replication) = &mut self.replication else {
            return;
        };
        let receivers: Vec<_> = match &self.role {
            Role::Host(host) => host
                .guests
                .iter()
                .filter(|(_, guest)| guest.in_scene)
                .filter_map(|(&connection, guest)| Some((connection, guest.peer?)))
                .collect(),
            Role::Guest(guest) => vec![(guest.host, HOST_PEER)],
        };
        let serial = self.scene.as_ref().map_or(0, |scene| scene.serial);
        for (peer, messages) in replication.write_messages(world, self.tick_count) {
            let receiver = receivers.iter().find(|&&(_, known)| known == peer);
            if let Some(&(connection, _)) = receiver {
                let mut message = wire::begin(MessageKind::TickMessages);
                message.write_unsigned(serial.into());
                message.append(messages.bytes(), messages.bit_count());
                send_message(&mut self.connections, connection, &message);
            }
        }
        replication.restore_decisions(world);
        if !self.tick_count.is_multiple_of(TICKS_PER_STATE) {
            return;
        }
        if world.entities().is_host() {
            world.share_all_with_peers(&NET_WRITE);
        }
        replication.collect(world);
        for (connection, peer) in receivers {
            if let Some(connection) = self.connections.get_mut(connection) {
                replication.send_to(peer, self.tick_count, connection);
            }
        }
    }

    fn sum_up_traffic(&mut self) {
        let replication = self.replication.as_mut();
        let listed = self.connections.list().into_iter();
        let connections = listed.filter_map(|connection| self.connections.get(connection));
        let sent_bytes = connections.map(|connection| connection.stats().sent_bytes);
        let sent_bytes: u64 = sent_bytes.sum();
        self.sent_traffic = SentTraffic {
            // Less than before when a connection was closed.
            bytes: sent_bytes.saturating_sub(self.sent_bytes_before),
            components: replication.map_or_else(Vec::new, WorldReplication::take_traffic),
        };
        self.sent_bytes_before = sent_bytes;
    }
    /// What this machine sent in the last whole second.
    pub fn sent_traffic(&self) -> &SentTraffic {
        &self.sent_traffic
    }

    pub fn describe(&self) -> Json {
        let players = self.players.iter().map(|player| {
            json_object! {
                "person": player.person.to_string(),
                "peer": player.peer,
            }
        });
        let listed = self.connections.list();
        let connections = listed.iter().filter_map(|connection| {
            let stats = self.connections.get(*connection)?.stats();
            Some(json_object! {
                "peer": self.peer_of(*connection).unwrap_or(HOST_PEER),
                "address": self.connections.describe_address(*connection),
                "round_trip_sec": stats.round_trip.map(|round_trip| round_trip.smoothed_sec),
                "sent_bytes": stats.sent_bytes,
                "received_bytes": stats.received_bytes,
                "lost_packets": stats.lost_packets,
            })
        });
        let mut described = json_object! {
            "role": if self.is_host() { "Host" } else { "Client" },
            "state": self.state().name(),
            "local_peer": self.local_peer(),
            "scene": self.scene.as_ref().map(|scene| scene.path.as_str()),
            "players": players.collect::<Vec<_>>(),
            "connections": connections.collect::<Vec<_>>(),
            "line": json_object! {
                "added_ping_ms": self.line_conditions().latency_sec * 2.0 * 1000.0,
                "jitter_ms": self.line_conditions().jitter_sec * 1000.0,
                "loss_percent": self.line_conditions().loss_rate * 100.0,
            },
        };
        if let Some(reason) = self.close_reason {
            described.set("close_reason", reason.name());
        }
        described
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        self.close(CloseReason::Left);
    }
}

fn send_message(connections: &mut Connections, to: ConnectionId, message: &BitWriter) {
    if let Some(connection) = connections.get_mut(to) {
        connection.send_message(message.bytes());
    }
}

fn make_version(world: &World) -> u64 {
    ReplicatedTypes::new(world)
        .hash()
        .wrapping_mul(31)
        .wrapping_add(SESSION_VERSION)
}

fn write_uuids(writer: &mut BitWriter, ids: &[Uuid]) {
    writer.write_unsigned(ids.len() as u64);
    ids.iter().for_each(|id| id.pack(writer, 0.0));
}
fn read_uuids(reader: &mut BitReader) -> Option<Vec<Uuid>> {
    let count = reader.read_unsigned_to((reader.bits_left() / UUID_BITS) as u64)?;
    (0..count).map(|_| Uuid::unpack(reader, 0.0)).collect()
}

fn has_everyone_once(mut people: Vec<PersonId>) -> bool {
    people.sort_unstable();
    people.iter().all(|person| person.0 != Uuid::NIL)
        && people.is_sorted_by(|left, right| left < right)
}
fn can_play_at_one_machine(people: &[PersonId]) -> bool {
    !people.is_empty()
        && people.len() <= MAX_PEOPLE_PER_MACHINE
        && has_everyone_once(people.to_vec())
}
