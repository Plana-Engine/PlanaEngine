use std::collections::BTreeMap;

use plana_core::NamedEnum;
use plana_core::bits::{BitReader, BitWriter};
use plana_core::bytes::to_hex;
use plana_core::uuid::Uuid;
use sha2::{Digest as _, Sha256};

use crate::connection::Connection;
use crate::line::{LineConditions, TransportOverLine};
use crate::transport::{NetAddress, NetPacket, Transport};
use crate::wire;

const PROTOCOL_MARK: u32 = 0x504E_4131; // changes with the layout of these packets
const OPENING_RESEND_SEC: f64 = 0.2;
const LONGEST_STEP_SEC: f64 = 0.25;
const CLOSE_COPIES: u32 = 3; // nobody answers a Close, so one is likely to arrive

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum CloseReason {
    /// The other side closed it.
    Left,
    /// Nothing came for too long.
    TimedOut,
    /// Nobody answered `connect`.
    NoAnswer,
    Full,
    BrokenData,
    DifferentGame,
    DifferentVersion,
    /// Someone who joins already plays at the host, or came back from another machine.
    SamePerson,
    /// The host sent them out, and lets them in no more.
    Kicked,
}

/// Opening: Request (salt), Challenge (ticket), Ticket (salt, ticket), then Data. The ticket is a hash that only the
/// accepting machine can make, so it keeps nothing in memory for whoever has not answered yet.
#[derive(Clone, Copy, PartialEq, Eq, NamedEnum)]
enum PacketKind {
    Request,
    Challenge,
    Ticket,
    Refusal,
    Data,
    Close,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct ConnectionId(u32);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConnectionEvent {
    Opened(ConnectionId),
    Closed(ConnectionId, CloseReason),
}

#[derive(Clone, Copy, Debug)]
pub struct ConnectionsConfig {
    /// How many other machines may connect; 0 takes nobody, as on a client.
    pub max_incoming: usize,
    pub timeout_sec: f64,
    pub connect_timeout_sec: f64,
}

impl Default for ConnectionsConfig {
    fn default() -> Self {
        Self {
            max_incoming: 0,
            timeout_sec: 15.0,
            connect_timeout_sec: 5.0,
        }
    }
}

struct Link {
    address: NetAddress,
    token: u64,
    connection: Connection,
}

struct Opening {
    address: NetAddress,
    salt: u64,
    ticket: Option<u64>,
    started_sec: f64,
    last_sent_sec: Option<f64>,
}

/// Every connection this machine has through one transport: opening them, telling them apart, noticing that one is gone.
/// A machine that only claims an address cannot open one, because the opening needs an answer from that address.
pub struct Connections {
    transport: TransportOverLine,
    config: ConnectionsConfig,
    secret: Uuid,
    /// Runs like the real clock but skips this machine's own pauses, which say nothing about the others.
    clock_sec: f64,
    last_real_sec: Option<f64>,
    next_id: u32,
    links: BTreeMap<ConnectionId, Link>,
    openings: BTreeMap<ConnectionId, Opening>,
    events: Vec<ConnectionEvent>,
}

impl Connections {
    pub fn new(transport: Box<dyn Transport>, config: ConnectionsConfig) -> Self {
        Self {
            transport: TransportOverLine::new(transport),
            config,
            secret: Uuid::new_random(),
            clock_sec: 0.0,
            last_real_sec: None,
            next_id: 1,
            links: BTreeMap::new(),
            openings: BTreeMap::new(),
            events: Vec::new(),
        }
    }

    fn take_id(&mut self) -> ConnectionId {
        let id = ConnectionId(self.next_id);
        self.next_id += 1;
        id
    }

    /// Opens or fails with an event.
    pub fn connect(&mut self, address: NetAddress) -> ConnectionId {
        let id = self.take_id();
        let opening = Opening {
            address,
            salt: Uuid::new_random().low,
            ticket: None,
            started_sec: self.clock_sec,
            last_sent_sec: None,
        };
        self.openings.insert(id, opening);
        id
    }

    /// No event comes for it. Messages sent just before may be lost.
    pub fn close(&mut self, id: ConnectionId, reason: CloseReason) {
        self.openings.remove(&id);
        let Some(link) = self.links.remove(&id) else {
            return;
        };
        let mut packet = wire::begin(PacketKind::Close);
        packet.write_bits(link.token, 64);
        wire::write_kind(&mut packet, reason);
        for _ in 0..CLOSE_COPIES {
            self.transport.send_at_once(&link.address, packet.bytes());
        }
    }
    pub fn close_all(&mut self, reason: CloseReason) {
        for id in self.list() {
            self.close(id, reason);
        }
        self.openings.clear();
    }
    fn drop_link(&mut self, id: ConnectionId, reason: CloseReason) {
        self.close(id, reason);
        self.events.push(ConnectionEvent::Closed(id, reason));
    }

    fn advance_clock(&mut self, real_now_sec: f64) {
        if let Some(last_sec) = self.last_real_sec {
            self.clock_sec += (real_now_sec - last_sec).clamp(0.0, LONGEST_STEP_SEC);
        }
        self.last_real_sec = Some(real_now_sec);
        self.transport.advance_to(self.clock_sec);
    }

    pub fn line_conditions(&self) -> LineConditions {
        self.transport.conditions()
    }
    /// Makes the line of this machine to all others worse, to test a game.
    pub fn set_line_conditions(&mut self, conditions: LineConditions) {
        self.transport.set_conditions(conditions);
    }

    /// Call it before the work of a frame and `send` after it, each with the time since any fixed moment.
    pub fn receive(&mut self, now_sec: f64) {
        self.advance_clock(now_sec);
        while let Some(packet) = self.transport.receive() {
            // A packet that makes no sense is dropped, as if it had been lost.
            _ = self.receive_packet(&packet);
        }
    }

    pub fn send(&mut self, now_sec: f64) {
        self.advance_clock(now_sec);
        let now_sec = self.clock_sec;
        let connect_timeout_sec = self.config.connect_timeout_sec;
        let silent = self.openings.extract_if(.., |_, opening| {
            now_sec - opening.started_sec > connect_timeout_sec
        });
        self.events
            .extend(silent.map(|(id, _)| ConnectionEvent::Closed(id, CloseReason::NoAnswer)));
        for opening in self.openings.values_mut() {
            if opening
                .last_sent_sec
                .is_none_or(|sent_sec| now_sec - sent_sec >= OPENING_RESEND_SEC)
            {
                opening.send(&mut self.transport, now_sec);
            }
        }
        let mut gone = Vec::new();
        for (&id, link) in &mut self.links {
            link.connection.advance(now_sec);
            if link.connection.silence_sec() > self.config.timeout_sec {
                gone.push(id);
                continue;
            }
            for bytes in link.connection.take_packets() {
                let mut packet = wire::begin(PacketKind::Data);
                packet.write_bits(link.token, 64);
                packet.write_bytes(&bytes);
                self.transport.send(&link.address, packet.bytes());
            }
        }
        for id in gone {
            self.drop_link(id, CloseReason::TimedOut);
        }
    }

    pub fn take_events(&mut self) -> Vec<ConnectionEvent> {
        std::mem::take(&mut self.events)
    }
    /// `None` until it has opened and once it is closed.
    pub fn get(&self, id: ConnectionId) -> Option<&Connection> {
        self.links.get(&id).map(|link| &link.connection)
    }
    pub fn get_mut(&mut self, id: ConnectionId) -> Option<&mut Connection> {
        self.links.get_mut(&id).map(|link| &mut link.connection)
    }
    pub fn list(&self) -> Vec<ConnectionId> {
        self.links.keys().copied().collect()
    }
    pub fn describe_address(&self, id: ConnectionId) -> String {
        self.links.get(&id).map_or_else(String::new, |link| {
            self.transport.describe_address(&link.address)
        })
    }

    fn receive_packet(&mut self, packet: &NetPacket) -> Option<()> {
        let from = &packet.from;
        let mut reader = BitReader::new(&packet.bytes);
        match wire::read_kind(&mut reader)? {
            PacketKind::Request => self.receive_request(from, &mut reader),
            PacketKind::Challenge => self.receive_challenge(from, &mut reader),
            PacketKind::Ticket => self.receive_ticket(from, &mut reader),
            PacketKind::Refusal => self.receive_refusal(from, &mut reader),
            PacketKind::Data => self.receive_data(from, &mut reader, packet.bytes.len()),
            PacketKind::Close => self.receive_close(from, &mut reader),
        }
    }

    fn refuse(&mut self, to: &NetAddress, salt: u64, reason: CloseReason) {
        let mut refusal = wire::begin(PacketKind::Refusal);
        refusal.write_bits(salt, 64);
        wire::write_kind(&mut refusal, reason);
        self.transport.send(to, refusal.bytes());
    }

    fn receive_request(&mut self, from: &NetAddress, reader: &mut BitReader) -> Option<()> {
        let mark = reader.read_bits(32)?;
        let salt = reader.read_bits(64)?;
        if self.config.max_incoming == 0 {
            return None;
        }
        if mark != u64::from(PROTOCOL_MARK) {
            self.refuse(from, salt, CloseReason::DifferentVersion);
            return None;
        }
        let mut challenge = wire::begin(PacketKind::Challenge);
        challenge.write_bits(salt, 64);
        challenge.write_bits(self.make_ticket(from, salt), 64);
        self.transport.send(from, challenge.bytes());
        Some(())
    }

    fn receive_challenge(&mut self, from: &NetAddress, reader: &mut BitReader) -> Option<()> {
        let salt = reader.read_bits(64)?;
        let ticket = reader.read_bits(64)?;
        let opening = self.openings.values_mut().find(|opening| {
            opening.address == *from && opening.salt == salt && opening.ticket.is_none()
        })?;
        opening.ticket = Some(ticket);
        opening.send(&mut self.transport, self.clock_sec);
        Some(())
    }

    fn receive_ticket(&mut self, from: &NetAddress, reader: &mut BitReader) -> Option<()> {
        let salt = reader.read_bits(64)?;
        let ticket = reader.read_bits(64)?;
        if self.config.max_incoming == 0 || ticket != self.make_ticket(from, salt) {
            return None;
        }
        let token = salt ^ ticket;
        if self.find_link(from, token).is_some() {
            return Some(()); // the same Ticket again, because our first packet has not arrived yet
        }
        // The program at that address started again before the old connection timed out.
        let replaced: Vec<_> = self
            .links
            .iter()
            .filter(|(_, link)| link.address == *from)
            .map(|(&id, _)| id)
            .collect();
        for id in replaced {
            self.drop_link(id, CloseReason::Left);
        }
        if self.links.len() >= self.config.max_incoming {
            self.refuse(from, salt, CloseReason::Full);
            return None;
        }
        let id = self.take_id();
        self.open_link(id, from, token);
        Some(())
    }

    fn receive_refusal(&mut self, from: &NetAddress, reader: &mut BitReader) -> Option<()> {
        let salt = reader.read_bits(64)?;
        let reason = wire::read_kind(reader)?;
        let is_refused = |opening: &Opening| opening.address == *from && opening.salt == salt;
        let id = self.find_opening(is_refused)?;
        self.openings.remove(&id);
        self.events.push(ConnectionEvent::Closed(id, reason));
        Some(())
    }

    fn receive_close(&mut self, from: &NetAddress, reader: &mut BitReader) -> Option<()> {
        let token = reader.read_bits(64)?;
        let reason = wire::read_kind(reader)?;
        let id = self.find_link(from, token)?;
        self.links.remove(&id);
        self.events.push(ConnectionEvent::Closed(id, reason));
        Some(())
    }

    fn receive_data(
        &mut self,
        from: &NetAddress,
        reader: &mut BitReader,
        packet_bytes: usize,
    ) -> Option<()> {
        let token = reader.read_bits(64)?;
        let id = if let Some(id) = self.find_link(from, token) {
            id
        } else {
            let id = self.find_opening(|opening| {
                opening.address == *from
                    && opening
                        .ticket
                        .is_some_and(|ticket| opening.salt ^ ticket == token)
            })?;
            self.openings.remove(&id);
            self.open_link(id, from, token);
            id
        };
        let understood = self.get_mut(id)?.receive_packet(reader, packet_bytes);
        if understood.is_none() {
            self.drop_link(id, CloseReason::BrokenData);
        }
        understood
    }

    fn open_link(&mut self, id: ConnectionId, address: &NetAddress, token: u64) {
        let link = Link {
            address: *address,
            token,
            connection: Connection::new(self.clock_sec),
        };
        self.links.insert(id, link);
        self.events.push(ConnectionEvent::Opened(id));
    }

    fn make_ticket(&self, address: &NetAddress, salt: u64) -> u64 {
        let mut writer = BitWriter::default();
        writer.write_bits(self.secret.high, 64);
        writer.write_bits(self.secret.low, 64);
        writer.write_bits(salt, 64);
        writer.write_bytes(address.bytes());
        let hash = to_hex(&Sha256::digest(writer.bytes()));
        u64::from_str_radix(&hash[..16], 16).expect("hexadecimal digits")
    }

    fn find_link(&self, address: &NetAddress, token: u64) -> Option<ConnectionId> {
        self.links
            .iter()
            .find(|(_, link)| link.address == *address && link.token == token)
            .map(|(&id, _)| id)
    }
    fn find_opening(&self, matches: impl Fn(&Opening) -> bool) -> Option<ConnectionId> {
        self.openings
            .iter()
            .find(|(_, opening)| matches(opening))
            .map(|(&id, _)| id)
    }
}

impl Opening {
    fn send(&mut self, transport: &mut dyn Transport, now_sec: f64) {
        let packet = if let Some(ticket) = self.ticket {
            let mut packet = wire::begin(PacketKind::Ticket);
            packet.write_bits(self.salt, 64);
            packet.write_bits(ticket, 64);
            packet
        } else {
            let mut packet = wire::begin(PacketKind::Request);
            packet.write_bits(PROTOCOL_MARK.into(), 32);
            packet.write_bits(self.salt, 64);
            // No answer is longer than its question, so nobody can use this machine to flood another one.
            packet.write_bits(0, 32);
            packet
        };
        transport.send(&self.address, packet.bytes());
        self.last_sent_sec = Some(now_sec);
    }
}
