//! A network inside one process, for tests.

use std::cell::RefCell;
use std::rc::Rc;

use crate::line::{Line, LineConditions};
use crate::transport::{NetAddress, NetPacket, Transport};

#[derive(Default)]
struct Wire {
    line: Line,
    sent_bytes: u64,
    transports: u8,
}

/// Has the delay and loss a test asks for. Time moves only through `advance_time`. A clone is the same network.
#[derive(Clone)]
pub struct LoopbackNetwork(Rc<RefCell<Wire>>);

/// A clone has the same address, as a program that starts again on the same machine.
#[derive(Clone)]
pub struct LoopbackTransport {
    network: LoopbackNetwork,
    address: NetAddress,
}

impl LoopbackNetwork {
    pub fn new(conditions: LineConditions) -> Self {
        Self(Rc::new(RefCell::new(Wire {
            line: Line::new(conditions),
            ..Wire::default()
        })))
    }

    pub fn make_transport(&self) -> LoopbackTransport {
        let mut wire = self.0.borrow_mut();
        wire.transports = wire
            .transports
            .checked_add(1)
            .expect("a loopback network has room for 255 transports");
        LoopbackTransport {
            network: self.clone(),
            address: NetAddress::new(&[wire.transports]),
        }
    }

    pub fn advance_time(&self, delta_sec: f64) {
        self.0.borrow_mut().line.now_sec += delta_sec;
    }
    pub fn now_sec(&self) -> f64 {
        self.0.borrow().line.now_sec
    }
    pub fn set_conditions(&self, conditions: LineConditions) {
        self.0.borrow_mut().line.conditions = conditions;
    }
    pub fn sent_bytes(&self) -> u64 {
        self.0.borrow().sent_bytes
    }
}

impl LoopbackTransport {
    pub fn address(&self) -> NetAddress {
        self.address
    }
}

impl Transport for LoopbackTransport {
    fn send(&mut self, to: &NetAddress, bytes: &[u8]) {
        let mut wire = self.network.0.borrow_mut();
        wire.sent_bytes += bytes.len() as u64;
        wire.line.send(self.address, *to, bytes);
    }
    fn receive(&mut self) -> Option<NetPacket> {
        let mut wire = self.network.0.borrow_mut();
        let arrived = wire.line.receive(|to| *to == self.address);
        arrived.map(|(_, packet)| packet)
    }
    fn describe_address(&self, address: &NetAddress) -> String {
        format!("loopback:{}", address.bytes()[0])
    }
}
