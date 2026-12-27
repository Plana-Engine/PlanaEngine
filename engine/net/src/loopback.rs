//! A network inside one process, for tests.

use std::cell::RefCell;
use std::rc::Rc;

use plana_core::random::RandomStream;

use crate::transport::{MAX_PACKET_BYTES, NetAddress, NetPacket, Transport};

#[derive(Clone, Copy, Debug)]
pub struct LoopbackOptions {
    pub latency_sec: f64,
    /// Added to the latency, drawn anew for each packet, so packets overtake each other.
    pub jitter_sec: f64,
    pub loss_rate: f32,
    pub duplicate_rate: f32,
    pub seed: u64,
}

impl Default for LoopbackOptions {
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

#[derive(Default)]
struct Line {
    options: LoopbackOptions,
    chances: RandomStream,
    on_the_way: Vec<PacketOnTheWay>,
    now_sec: f64,
    sent_packets: u64,
    sent_bytes: u64,
    next_order: u64,
    transports: u8,
}

/// Has the delay and loss a test asks for. Time moves only through `advance_time` and the chances come from the seed, so
/// a run repeats exactly. A clone is the same network.
#[derive(Clone)]
pub struct LoopbackNetwork(Rc<RefCell<Line>>);

/// A clone has the same address, as a program that starts again on the same machine.
#[derive(Clone)]
pub struct LoopbackTransport {
    network: LoopbackNetwork,
    address: NetAddress,
}

impl LoopbackNetwork {
    pub fn new(options: LoopbackOptions) -> Self {
        Self(Rc::new(RefCell::new(Line {
            options,
            chances: RandomStream::new(options.seed),
            ..Line::default()
        })))
    }

    pub fn make_transport(&self) -> LoopbackTransport {
        let mut line = self.0.borrow_mut();
        line.transports = line
            .transports
            .checked_add(1)
            .expect("a loopback network has room for 255 transports");
        LoopbackTransport {
            network: self.clone(),
            address: NetAddress::new(&[line.transports]),
        }
    }

    pub fn advance_time(&self, delta_sec: f64) {
        self.0.borrow_mut().now_sec += delta_sec;
    }
    pub fn now_sec(&self) -> f64 {
        self.0.borrow().now_sec
    }
    /// The chances go on from where they are, whatever the seed says.
    pub fn set_options(&self, options: LoopbackOptions) {
        self.0.borrow_mut().options = options;
    }
    pub fn sent_packets(&self) -> u64 {
        self.0.borrow().sent_packets
    }
    pub fn sent_bytes(&self) -> u64 {
        self.0.borrow().sent_bytes
    }
}

impl Line {
    fn send(&mut self, from: NetAddress, to: NetAddress, bytes: &[u8]) {
        assert!(bytes.len() <= MAX_PACKET_BYTES);
        self.sent_packets += 1;
        self.sent_bytes += bytes.len() as u64;
        if self.chances.next_f32() < self.options.loss_rate {
            return;
        }
        self.send_copy(from, to, bytes);
        if self.chances.next_f32() < self.options.duplicate_rate {
            self.send_copy(from, to, bytes);
        }
    }

    fn send_copy(&mut self, from: NetAddress, to: NetAddress, bytes: &[u8]) {
        let jitter_sec = self.options.jitter_sec * f64::from(self.chances.next_f32());
        self.on_the_way.push(PacketOnTheWay {
            to,
            packet: NetPacket {
                from,
                bytes: bytes.to_vec(),
            },
            arrives_at_sec: self.now_sec + self.options.latency_sec + jitter_sec,
            order: self.next_order,
        });
        self.next_order += 1;
    }

    fn receive(&mut self, at: NetAddress) -> Option<NetPacket> {
        let (next, _) = self
            .on_the_way
            .iter()
            .enumerate()
            .filter(|(_, each)| each.to == at && each.arrives_at_sec <= self.now_sec)
            .min_by(|(_, left), (_, right)| {
                (left.arrives_at_sec.total_cmp(&right.arrives_at_sec))
                    .then(left.order.cmp(&right.order))
            })?;
        Some(self.on_the_way.remove(next).packet)
    }
}

impl LoopbackTransport {
    pub fn address(&self) -> NetAddress {
        self.address
    }
}

impl Transport for LoopbackTransport {
    fn send(&mut self, to: &NetAddress, bytes: &[u8]) {
        self.network.0.borrow_mut().send(self.address, *to, bytes);
    }
    fn receive(&mut self) -> Option<NetPacket> {
        self.network.0.borrow_mut().receive(self.address)
    }
    fn describe_address(&self, address: &NetAddress) -> String {
        format!("loopback:{}", address.bytes()[0])
    }
}
