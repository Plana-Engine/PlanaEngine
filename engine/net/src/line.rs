use plana_core::random::RandomStream;

use crate::transport::{MAX_PACKET_BYTES, NetAddress, NetPacket, Transport};

/// How bad a line between machines is, for tests. Each packet meets it on its own, on the way there and on the way back.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LineConditions {
    pub latency_sec: f64,
    /// Up to this much more, drawn anew for each packet, so packets overtake each other.
    pub jitter_sec: f64,
    pub loss_rate: f32,
    pub duplicate_rate: f32,
    /// Of the first conditions of a line. Those after them go on with its chances.
    pub seed: u64,
}

impl Default for LineConditions {
    fn default() -> Self {
        Self {
            latency_sec: 0.0,
            jitter_sec: 0.0,
            loss_rate: 0.0,
            duplicate_rate: 0.0,
            seed: 1,
        }
    }
}

struct PacketOnTheWay {
    to: NetAddress,
    packet: NetPacket,
    arrives_at_sec: f64,
    order: u64,
}

/// Delays and loses packets. Time moves only through `now_sec` and the chances come from the seed, so a run repeats
/// exactly.
#[derive(Default)]
pub(crate) struct Line {
    pub conditions: LineConditions,
    pub now_sec: f64,
    chances: RandomStream,
    on_the_way: Vec<PacketOnTheWay>,
    next_order: u64,
}

impl Line {
    pub fn new(conditions: LineConditions) -> Self {
        Self {
            conditions,
            chances: RandomStream::new(conditions.seed),
            ..Self::default()
        }
    }

    pub fn send(&mut self, from: NetAddress, to: NetAddress, bytes: &[u8]) {
        assert!(bytes.len() <= MAX_PACKET_BYTES);
        if self.chances.next_f32() < self.conditions.loss_rate {
            return;
        }
        self.send_copy(from, to, bytes);
        if self.chances.next_f32() < self.conditions.duplicate_rate {
            self.send_copy(from, to, bytes);
        }
    }

    fn send_copy(&mut self, from: NetAddress, to: NetAddress, bytes: &[u8]) {
        let jitter_sec = self.conditions.jitter_sec * f64::from(self.chances.next_f32());
        self.on_the_way.push(PacketOnTheWay {
            to,
            packet: NetPacket {
                from,
                bytes: bytes.to_vec(),
            },
            arrives_at_sec: self.now_sec + self.conditions.latency_sec + jitter_sec,
            order: self.next_order,
        });
        self.next_order += 1;
    }

    /// The next packet that has arrived at an address that `is_there` accepts, with that address.
    pub fn receive(
        &mut self,
        is_there: impl Fn(&NetAddress) -> bool,
    ) -> Option<(NetAddress, NetPacket)> {
        let (next, _) = self
            .on_the_way
            .iter()
            .enumerate()
            .filter(|(_, each)| is_there(&each.to) && each.arrives_at_sec <= self.now_sec)
            .min_by(|(_, left), (_, right)| {
                (left.arrives_at_sec.total_cmp(&right.arrives_at_sec))
                    .then(left.order.cmp(&right.order))
            })?;
        let arrived = self.on_the_way.remove(next);
        Some((arrived.to, arrived.packet))
    }

    fn changes_nothing(&self) -> bool {
        self.on_the_way.is_empty()
            && self.conditions
                == LineConditions {
                    seed: self.conditions.seed,
                    ..LineConditions::default()
                }
    }
}

/// Another transport, over a line that can be made worse while a game runs. One machine that does so is enough: its line
/// carries both what it sends and what it receives.
pub(crate) struct TransportOverLine {
    transport: Box<dyn Transport>,
    line: Line,
}

impl TransportOverLine {
    /// Stands for this machine, whose own address no transport tells.
    const HERE: NetAddress = NetAddress::NONE;

    pub fn new(transport: Box<dyn Transport>) -> Self {
        Self {
            transport,
            line: Line::default(),
        }
    }

    pub fn conditions(&self) -> LineConditions {
        self.line.conditions
    }
    pub fn set_conditions(&mut self, conditions: LineConditions) {
        self.line.conditions = conditions;
    }

    /// Lets go what has reached the end of the line.
    pub fn advance_to(&mut self, now_sec: f64) {
        self.line.now_sec = now_sec;
        while let Some((to, packet)) = self.line.receive(|to| *to != Self::HERE) {
            self.transport.send(&to, &packet.bytes);
        }
    }

    /// Around the line, for the last packets of a game, after which nobody advances it any more.
    pub fn send_at_once(&mut self, to: &NetAddress, bytes: &[u8]) {
        self.transport.send(to, bytes);
    }
}

impl Transport for TransportOverLine {
    fn send(&mut self, to: &NetAddress, bytes: &[u8]) {
        if self.line.changes_nothing() {
            self.transport.send(to, bytes);
        } else {
            self.line.send(Self::HERE, *to, bytes);
        }
    }

    fn receive(&mut self) -> Option<NetPacket> {
        if self.line.changes_nothing() {
            return self.transport.receive();
        }
        while let Some(packet) = self.transport.receive() {
            // Another program can send more than an engine does.
            if packet.bytes.len() <= MAX_PACKET_BYTES {
                self.line.send(packet.from, Self::HERE, &packet.bytes);
            }
        }
        self.line
            .receive(|to| *to == Self::HERE)
            .map(|(_, packet)| packet)
    }

    fn describe_address(&self, address: &NetAddress) -> String {
        self.transport.describe_address(address)
    }
}
