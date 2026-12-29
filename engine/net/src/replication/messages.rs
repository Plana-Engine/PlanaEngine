//! The messages that happened on one machine and that all of them read.

use plana_core::bits::{BitReader, BitWriter};
use plana_world::components::NET_WRITE;
use plana_world::world::World;
use plana_world::world::entities::HOST_PEER;
use plana_world::world::events::{MessageFromPeer, PackedMessage};

use super::WorldReplication;
use super::item::{read_value, write_value};

/// What happened in one tick of another machine.
pub(super) struct TickMessages {
    tick: u64,
    messages: Vec<PackedMessage>,
}

fn read_messages(reader: &mut BitReader) -> Option<TickMessages> {
    let tick = reader.read_unsigned()?;
    let mut messages = Vec::new();
    while reader.read_bool()? {
        messages.push(PackedMessage {
            kind: reader.read_unsigned()? as usize,
            bits: read_value(reader)?,
        });
    }
    Some(TickMessages { tick, messages })
}

impl WorldReplication {
    /// `None` means the peer does not speak the same protocol.
    #[must_use]
    pub fn receive_messages(&mut self, peer: u32, reader: &mut BitReader) -> Option<()> {
        let messages = read_messages(reader)?;
        self.peers.get_mut(&peer)?.messages.push_back(messages);
        Some(())
    }

    /// Puts what happened elsewhere into the messages of this tick, once the state of its tick has come. Returns the
    /// peers that do not speak the same protocol.
    pub fn deliver_messages(&mut self, world: &mut World) -> Vec<u32> {
        let mut broken = Vec::new();
        for (&peer, from) in &mut self.peers {
            let latest_tick = from.receiver.latest_tick();
            while let Some(happened) = from
                .messages
                .pop_front_if(|happened| happened.tick <= latest_tick)
            {
                for message in happened.messages {
                    let mut reader = BitReader::new(message.bits.bytes());
                    let kind = message.kind;
                    match world.write_message_from_peer(&NET_WRITE, peer, kind, &mut reader) {
                        MessageFromPeer::Written => self.delivered.push((peer, message)),
                        MessageFromPeer::Refused => {
                            log::debug!("A message of peer {peer} was refused");
                        }
                        MessageFromPeer::Broken => broken.push(peer),
                    }
                }
            }
        }
        broken
    }

    /// At the end of a tick, before the messages of the world are cleared: what this machine tells each peer. The host
    /// also passes on what its guests wrote.
    pub fn write_messages(&mut self, world: &World, tick: u64) -> Vec<(u32, BitWriter)> {
        let written = world.pack_written_messages(&NET_WRITE);
        let mut delivered = std::mem::take(&mut self.delivered);
        if self.local_peer != HOST_PEER {
            delivered.clear();
        }
        let write_for = |peer| {
            let passed_on = delivered.iter().filter(|&&(from, _)| from != peer);
            let mut messages = passed_on
                .map(|(_, message)| message)
                .chain(&written)
                .peekable();
            messages.peek()?;
            let mut bits = BitWriter::default();
            bits.write_unsigned(tick);
            for message in messages {
                bits.write_bool(true);
                bits.write_unsigned(message.kind as u64);
                write_value(&mut bits, &message.bits);
            }
            bits.write_bool(false);
            Some((peer, bits))
        };
        self.peers.keys().copied().filter_map(write_for).collect()
    }
}
