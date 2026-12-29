/// Where a packet goes to or came from. Only the transport that made it knows what the bytes mean, so an IP address and
/// the user id of an online service both fit.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord)]
pub struct NetAddress {
    bytes: [u8; Self::MAX_BYTES],
    size: u8,
}

impl NetAddress {
    pub const MAX_BYTES: usize = 32;
    pub(crate) const NONE: Self = Self {
        bytes: [0; Self::MAX_BYTES],
        size: 0,
    };

    pub fn new(address: &[u8]) -> Self {
        let mut bytes = [0; Self::MAX_BYTES];
        bytes[..address.len()].copy_from_slice(address);
        Self {
            bytes,
            size: address.len() as u8,
        }
    }
    pub fn bytes(&self) -> &[u8] {
        &self.bytes[..usize::from(self.size)]
    }
}

#[derive(Clone, Debug)]
pub struct NetPacket {
    pub from: NetAddress,
    pub bytes: Vec<u8>,
}

/// Moves single small packets between machines and promises nothing: a packet may be lost, come twice or come late.
/// Order, resending and splitting are written once, in `Connection`.
pub trait Transport {
    fn send(&mut self, to: &NetAddress, bytes: &[u8]);
    /// The next packet that has arrived, without waiting for one.
    fn receive(&mut self) -> Option<NetPacket>;
    fn describe_address(&self, address: &NetAddress) -> String;
}

/// The largest packet any transport has to carry. EOS relays take 1170 bytes and an internet path 1200 or more.
pub const MAX_PACKET_BYTES: usize = 1160;
