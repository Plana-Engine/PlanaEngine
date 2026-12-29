use std::collections::{BTreeMap, VecDeque};

use plana_core::bits::{BitReader, BitWriter};

use crate::transport::MAX_PACKET_BYTES;

/// What `Connections` puts before a packet: its kind and the token.
pub const ENVELOPE_BYTES: usize = 9;
const MAX_HEADER_BYTES: usize = 64;
/// The most one `send_state` takes.
pub const MAX_STATE_BYTES: usize = MAX_PACKET_BYTES - ENVELOPE_BYTES - MAX_HEADER_BYTES;

const MIN_PART_BYTES: usize = 32; // a smaller rest of a packet stays empty
const PART_HEADER_BYTES: usize = 16;
const MAX_STREAM_BYTES_IN_FLIGHT: usize = 256 * 1024;
const MAX_MESSAGE_BYTES: usize = 64 * 1024 * 1024;
const MESSAGE_SIZE_BYTES: usize = 4;
const FIRST_SEND_WINDOW_BYTES: f64 = 16.0 * 1024.0;
const SMALLEST_SEND_WINDOW_BYTES: f64 = 4.0 * 1024.0;

const KEEP_ALIVE_SEC: f64 = 0.25;
const FIRST_ROUND_TRIP_SEC: f64 = 0.2;
const SMALLEST_LOSS_DELAY_SEC: f64 = 0.05;
const ACK_DELAY_SEC: f64 = 0.05; // the other side answers once a frame
const PACKETS_LATER_UNTIL_LOST: u32 = 3;

/// What became of a state packet: exactly one of these comes for each `send_state`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StateDelivery {
    pub packet_number: u32,
    pub arrived: bool,
}

#[derive(Clone, Debug)]
pub struct ReceivedState {
    pub packet_number: u32,
    pub bytes: Vec<u8>,
}

/// How long a packet and its answer take, smoothed over the last packets.
#[derive(Clone, Copy, Debug)]
pub struct RoundTrip {
    pub smoothed_sec: f64,
    pub variance_sec: f64,
}

impl RoundTrip {
    fn starting_at(sample_sec: f64) -> Self {
        Self {
            smoothed_sec: sample_sec,
            variance_sec: sample_sec * 0.5,
        }
    }
    fn take(&mut self, sample_sec: f64) {
        let off_sec = (sample_sec - self.smoothed_sec).abs();
        self.variance_sec += (off_sec - self.variance_sec) * 0.25;
        self.smoothed_sec += (sample_sec - self.smoothed_sec) * 0.125;
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub struct ConnectionStats {
    /// `None` until the first answer came.
    pub round_trip: Option<RoundTrip>,
    pub sent_packets: u64,
    pub sent_bytes: u64,
    pub received_packets: u64,
    pub received_bytes: u64,
    pub lost_packets: u64,
}

/// Which of the packets before the largest one arrived; bit 0 is the packet right before it.
#[derive(Clone, Copy, Default)]
struct EarlierPackets([u64; 4]);

impl EarlierPackets {
    const COUNT: u32 = 256;

    fn contains(&self, bit: u32) -> bool {
        self.0[(bit / 64) as usize] >> (bit % 64) & 1 != 0
    }
    fn insert(&mut self, bit: u32) {
        self.0[(bit / 64) as usize] |= 1 << (bit % 64);
    }
    fn shift(&mut self, count: u32) {
        let (words, bits) = ((count / 64) as usize, count % 64);
        self.0 = std::array::from_fn(|index| {
            let word = |back: usize| {
                index
                    .checked_sub(words + back)
                    .map_or(0, |from| self.0[from])
            };
            let carried = word(1).checked_shr(64 - bits).unwrap_or(0);
            word(0) << bits | carried
        });
    }

    fn write(&self, writer: &mut BitWriter) {
        let used = self
            .0
            .iter()
            .rposition(|&word| word != 0)
            .map_or(0, |last| last + 1);
        for &word in &self.0[..used] {
            writer.write_bool(true);
            writer.write_bits(word, 64);
        }
        writer.write_bool(false);
    }
    fn read(reader: &mut BitReader) -> Option<Self> {
        let mut read = Self::default();
        let mut words = read.0.iter_mut();
        while reader.read_bool()? {
            let Some(word) = words.next() else {
                return reader.fail();
            };
            *word = reader.read_bits(64)?;
        }
        Some(read)
    }
}

/// A part of the endless stream of bytes that the messages make up.
#[derive(Clone, Copy)]
struct StreamPart {
    offset: u64,
    size: usize,
}

struct PacketInFlight {
    sent_at_sec: f64,
    part: Option<StreamPart>,
    has_state: bool,
}

/// What a packet is sent for. Every packet also carries the acks.
#[derive(Clone, Copy)]
enum Outgoing<'a> {
    State(&'a [u8]),
    Messages,
    /// The other side does not answer it, or the two would answer each other for ever.
    AckOnly,
}

/// One end of a conversation between two machines, over packets that may be lost, doubled or reordered. It carries
/// messages (any size, all of them, in order) and states (one packet each, never resent: the sender hears which ones
/// were lost and sends the newest values instead). It knows no transport and no clock; `Connections` feeds it.
pub struct Connection {
    now_sec: f64,
    last_received_sec: f64,
    last_sent_sec: f64,
    stats: ConnectionStats,
    packets: Vec<Vec<u8>>,

    next_packet_number: u32,
    in_flight: BTreeMap<u32, PacketInFlight>,
    /// When the packets that were taken for lost were sent, as long as their acks can still come. Those tell that the
    /// way has become longer; without them every later packet would be taken for lost as well.
    given_up: BTreeMap<u32, f64>,
    deliveries: Vec<StateDelivery>,

    /// 0 before the first packet.
    largest_received: u32,
    received_before: EarlierPackets,
    owes_ack: bool,
    states: Vec<ReceivedState>,

    /// The stream from the first byte that has not arrived; `outgoing_offset` is where that one lies in the stream.
    outgoing: VecDeque<u8>,
    outgoing_offset: u64,
    next_offset_to_send: u64,
    arrived_parts: BTreeMap<u64, usize>,
    parts_to_resend: VecDeque<StreamPart>,
    bytes_in_flight: usize,

    /// How much may be under way at once: grows while packets arrive, halves when one is lost.
    send_window_bytes: f64,
    slow_growth_from_bytes: f64,
    window_cut_at_sec: Option<f64>,

    next_offset_to_receive: u64,
    early_parts: BTreeMap<u64, Vec<u8>>,
    incoming: Vec<u8>,
    messages: VecDeque<Vec<u8>>,
}

impl Connection {
    pub fn new(now_sec: f64) -> Self {
        Self {
            now_sec,
            last_received_sec: now_sec,
            // The first packet goes at once: it opens the other end.
            last_sent_sec: now_sec - KEEP_ALIVE_SEC,
            stats: ConnectionStats::default(),
            packets: Vec::new(),
            next_packet_number: 1,
            in_flight: BTreeMap::new(),
            given_up: BTreeMap::new(),
            deliveries: Vec::new(),
            largest_received: 0,
            received_before: EarlierPackets::default(),
            owes_ack: false,
            states: Vec::new(),
            outgoing: VecDeque::new(),
            outgoing_offset: 0,
            next_offset_to_send: 0,
            arrived_parts: BTreeMap::new(),
            parts_to_resend: VecDeque::new(),
            bytes_in_flight: 0,
            send_window_bytes: FIRST_SEND_WINDOW_BYTES,
            slow_growth_from_bytes: MAX_STREAM_BYTES_IN_FLIGHT as f64,
            window_cut_at_sec: None,
            next_offset_to_receive: 0,
            early_parts: BTreeMap::new(),
            incoming: Vec::new(),
            messages: VecDeque::new(),
        }
    }

    pub fn send_message(&mut self, message: &[u8]) {
        assert!(
            message.len() <= MAX_MESSAGE_BYTES,
            "a message of {} bytes is too large",
            message.len()
        );
        self.outgoing.extend((message.len() as u32).to_le_bytes());
        self.outgoing.extend(message);
    }
    pub fn take_message(&mut self) -> Option<Vec<u8>> {
        self.messages.pop_front()
    }

    /// Returns the number of the packet that carries it.
    pub fn send_state(&mut self, state: &[u8]) -> u32 {
        assert!(
            state.len() <= MAX_STATE_BYTES,
            "a state of {} bytes does not fit a packet",
            state.len()
        );
        self.write_packet(Outgoing::State(state))
    }
    pub fn take_state_deliveries(&mut self) -> Vec<StateDelivery> {
        std::mem::take(&mut self.deliveries)
    }
    pub fn take_states(&mut self) -> Vec<ReceivedState> {
        std::mem::take(&mut self.states)
    }

    pub fn stats(&self) -> &ConnectionStats {
        &self.stats
    }

    // For `Connections`

    pub fn take_packets(&mut self) -> Vec<Vec<u8>> {
        std::mem::take(&mut self.packets)
    }
    pub fn silence_sec(&self) -> f64 {
        self.now_sec - self.last_received_sec
    }

    pub fn advance(&mut self, now_sec: f64) {
        self.now_sec = now_sec;
        let lost_before_sec = now_sec - self.loss_delay_sec();
        while let Some(oldest) = self.in_flight.first_entry()
            && oldest.get().sent_at_sec < lost_before_sec
        {
            let (packet_number, packet) = oldest.remove_entry();
            self.packet_lost(packet_number, &packet);
        }
        while (self.bytes_in_flight as f64) < self.send_window_bytes
            && (!self.parts_to_resend.is_empty() || self.next_offset_to_send < self.sendable_end())
        {
            self.write_packet(Outgoing::Messages);
        }
        if self.owes_ack || now_sec - self.last_sent_sec >= KEEP_ALIVE_SEC {
            self.write_packet(Outgoing::AckOnly);
        }
    }

    /// `None` means the bytes cannot come from the same protocol.
    #[must_use]
    pub fn receive_packet(&mut self, packet: &mut BitReader, packet_bytes: usize) -> Option<()> {
        let packet_number = packet.read_bits(32)? as u32;
        let largest_acked = packet.read_bits(32)? as u32;
        let earlier_acked = EarlierPackets::read(packet)?;
        let elicits_ack = packet.read_bool()?;
        let state = if packet.read_bool()? {
            let size = packet.read_unsigned_to(MAX_STATE_BYTES as u64)?;
            Some(packet.read_bytes(size as usize)?)
        } else {
            None
        };
        let part = if packet.read_bool()? {
            let offset = packet.read_unsigned()?;
            let size = packet.read_unsigned_to(MAX_PACKET_BYTES as u64)?;
            Some((offset, packet.read_bytes(size as usize)?))
        } else {
            None
        };
        if packet_number == 0 || largest_acked >= self.next_packet_number {
            return None;
        }
        self.last_received_sec = self.now_sec;
        self.stats.received_packets += 1;
        self.stats.received_bytes += packet_bytes as u64;
        self.read_acks(largest_acked, &earlier_acked);
        if self.was_received(packet_number) {
            return Some(());
        }
        self.note_received(packet_number);
        self.owes_ack |= elicits_ack;
        self.states.extend(state.map(|bytes| ReceivedState {
            packet_number,
            bytes,
        }));
        match part {
            Some((offset, bytes)) => self.receive_part(offset, bytes),
            None => Some(()),
        }
    }

    fn write_packet(&mut self, outgoing: Outgoing) -> u32 {
        let elicits_ack = !matches!(outgoing, Outgoing::AckOnly);
        let state = match outgoing {
            Outgoing::State(state) => Some(state),
            _ => None,
        };
        let packet_number = self.next_packet_number;
        self.next_packet_number += 1;
        let mut writer = BitWriter::default();
        writer.write_bits(packet_number.into(), 32);
        writer.write_bits(self.largest_received.into(), 32);
        self.received_before.write(&mut writer);
        writer.write_bool(elicits_ack);
        writer.write_bool(state.is_some());
        if let Some(state) = state {
            writer.write_unsigned(state.len() as u64);
            writer.write_bytes(state);
        }
        let room = MAX_PACKET_BYTES - ENVELOPE_BYTES - writer.bytes().len();
        let part = if elicits_ack {
            self.next_part_to_send(room)
        } else {
            None
        };
        writer.write_bool(part.is_some());
        if let Some(part) = part {
            writer.write_unsigned(part.offset);
            writer.write_unsigned(part.size as u64);
            let begin = (part.offset - self.outgoing_offset) as usize;
            let bytes: Vec<u8> = self
                .outgoing
                .range(begin..begin + part.size)
                .copied()
                .collect();
            writer.write_bytes(&bytes);
            self.bytes_in_flight += part.size;
        }
        if elicits_ack {
            let packet = PacketInFlight {
                sent_at_sec: self.now_sec,
                part,
                has_state: state.is_some(),
            };
            self.in_flight.insert(packet_number, packet);
        }
        self.owes_ack = false;
        self.last_sent_sec = self.now_sec;
        self.stats.sent_packets += 1;
        self.stats.sent_bytes += writer.bytes().len() as u64;
        self.packets.push(writer.into_bytes());
        packet_number
    }

    /// Where the bytes that may be under way now end.
    fn sendable_end(&self) -> u64 {
        self.outgoing_offset + self.outgoing.len().min(MAX_STREAM_BYTES_IN_FLIGHT) as u64
    }

    fn next_part_to_send(&mut self, room: usize) -> Option<StreamPart> {
        if room < PART_HEADER_BYTES + MIN_PART_BYTES
            || self.bytes_in_flight as f64 >= self.send_window_bytes
        {
            return None;
        }
        let largest = room - PART_HEADER_BYTES;
        // A part that was taken for lost can arrive late, and then its bytes are gone from `outgoing`.
        while let Some(mut lost) = self.parts_to_resend.pop_front() {
            let known = self.outgoing_offset.saturating_sub(lost.offset) as usize;
            if known >= lost.size {
                continue;
            }
            lost.offset += known as u64;
            lost.size -= known;
            let part = StreamPart {
                offset: lost.offset,
                size: lost.size.min(largest),
            };
            if part.size < lost.size {
                self.parts_to_resend.push_front(StreamPart {
                    offset: lost.offset + part.size as u64,
                    size: lost.size - part.size,
                });
            }
            return Some(part);
        }
        let size = self.sendable_end().saturating_sub(self.next_offset_to_send) as usize;
        if size == 0 {
            return None;
        }
        let part = StreamPart {
            offset: self.next_offset_to_send,
            size: size.min(largest),
        };
        self.next_offset_to_send += part.size as u64;
        Some(part)
    }

    /// True as well for a packet too old to tell: its sender took it for lost long ago.
    fn was_received(&self, packet_number: u32) -> bool {
        match self.largest_received.checked_sub(packet_number) {
            None => false,
            Some(0) => true,
            Some(before) => {
                before > EarlierPackets::COUNT || self.received_before.contains(before - 1)
            }
        }
    }

    fn note_received(&mut self, packet_number: u32) {
        if packet_number < self.largest_received {
            self.received_before
                .insert(self.largest_received - packet_number - 1);
            return;
        }
        let newer = packet_number - self.largest_received;
        if newer > EarlierPackets::COUNT {
            self.received_before = EarlierPackets::default();
        } else {
            self.received_before.shift(newer);
            if self.largest_received != 0 {
                self.received_before.insert(newer - 1);
            }
        }
        self.largest_received = packet_number;
    }

    fn read_acks(&mut self, largest: u32, earlier: &EarlierPackets) {
        let has_arrived = |packet_number: u32| {
            let before = largest - packet_number;
            before == 0 || (before <= EarlierPackets::COUNT && earlier.contains(before - 1))
        };
        let settled: Vec<_> = self
            .in_flight
            .extract_if(..=largest, |&packet_number, _| {
                has_arrived(packet_number) || largest - packet_number >= PACKETS_LATER_UNTIL_LOST
            })
            .collect();
        let late: Vec<_> = self
            .given_up
            .extract_if(..=largest, |&packet_number, _| {
                has_arrived(packet_number) || largest - packet_number > EarlierPackets::COUNT
            })
            .filter(|&(packet_number, _)| has_arrived(packet_number))
            .collect();
        for (_, sent_at_sec) in late {
            self.measure_round_trip(self.now_sec - sent_at_sec);
        }
        for (packet_number, packet) in settled {
            if has_arrived(packet_number) {
                self.packet_arrived(packet_number, &packet);
            } else {
                self.packet_lost(packet_number, &packet);
            }
        }
    }

    fn note_delivery(&mut self, packet_number: u32, packet: &PacketInFlight, arrived: bool) {
        if packet.has_state {
            self.deliveries.push(StateDelivery {
                packet_number,
                arrived,
            });
        }
    }

    fn packet_arrived(&mut self, packet_number: u32, packet: &PacketInFlight) {
        self.measure_round_trip(self.now_sec - packet.sent_at_sec);
        self.note_delivery(packet_number, packet, true);
        if let Some(part) = packet.part {
            self.bytes_in_flight -= part.size;
            let size = part.size as f64;
            self.send_window_bytes += if self.send_window_bytes < self.slow_growth_from_bytes {
                size
            } else {
                size * MAX_PACKET_BYTES as f64 / self.send_window_bytes
            };
            self.send_window_bytes = self
                .send_window_bytes
                .min(MAX_STREAM_BYTES_IN_FLIGHT as f64);
            self.mark_part_arrived(part);
        }
    }

    fn packet_lost(&mut self, packet_number: u32, packet: &PacketInFlight) {
        self.stats.lost_packets += 1;
        self.given_up.insert(packet_number, packet.sent_at_sec);
        self.note_delivery(packet_number, packet, false);
        if let Some(part) = packet.part {
            self.bytes_in_flight -= part.size;
            self.parts_to_resend.push_back(part);
            // The packets lost together count as one sign of a full line.
            if self
                .window_cut_at_sec
                .is_none_or(|cut_at_sec| packet.sent_at_sec > cut_at_sec)
            {
                self.window_cut_at_sec = Some(self.now_sec);
                self.send_window_bytes =
                    (self.send_window_bytes * 0.5).max(SMALLEST_SEND_WINDOW_BYTES);
                self.slow_growth_from_bytes = self.send_window_bytes;
            }
        }
    }

    fn measure_round_trip(&mut self, sample_sec: f64) {
        match &mut self.stats.round_trip {
            Some(round_trip) => round_trip.take(sample_sec),
            first => *first = Some(RoundTrip::starting_at(sample_sec)),
        }
    }

    fn loss_delay_sec(&self) -> f64 {
        self.stats
            .round_trip
            .map_or(FIRST_ROUND_TRIP_SEC * 2.0, |round_trip| {
                (round_trip.smoothed_sec + 4.0 * round_trip.variance_sec)
                    .max(SMALLEST_LOSS_DELAY_SEC)
                    + ACK_DELAY_SEC
            })
    }

    fn mark_part_arrived(&mut self, part: StreamPart) {
        let known = self.arrived_parts.entry(part.offset).or_default();
        *known = part.size.max(*known);
        let mut arrived_to = self.outgoing_offset;
        while let Some(first) = self.arrived_parts.first_entry()
            && *first.key() <= arrived_to
        {
            let (offset, size) = first.remove_entry();
            arrived_to = arrived_to.max(offset + size as u64);
        }
        self.outgoing
            .drain(..(arrived_to - self.outgoing_offset) as usize);
        self.outgoing_offset = arrived_to;
    }

    fn receive_part(&mut self, offset: u64, bytes: Vec<u8>) -> Option<()> {
        if offset > self.next_offset_to_receive + MAX_STREAM_BYTES_IN_FLIGHT as u64 {
            return None;
        }
        if offset + bytes.len() as u64 <= self.next_offset_to_receive {
            return Some(());
        }
        let kept = self.early_parts.entry(offset).or_default();
        if kept.len() < bytes.len() {
            *kept = bytes;
        }
        while let Some(first) = self.early_parts.first_entry()
            && *first.key() <= self.next_offset_to_receive
        {
            let (offset, bytes) = first.remove_entry();
            let known = (self.next_offset_to_receive - offset) as usize;
            if let Some(fresh) = bytes.get(known..) {
                self.incoming.extend_from_slice(fresh);
                self.next_offset_to_receive += fresh.len() as u64;
            }
        }
        self.split_messages()
    }

    fn split_messages(&mut self) -> Option<()> {
        let mut rest = &self.incoming[..];
        while let Some((size, after_size)) = rest.split_first_chunk::<MESSAGE_SIZE_BYTES>() {
            let size = u32::from_le_bytes(*size) as usize;
            if size > MAX_MESSAGE_BYTES {
                return None;
            }
            let Some((message, after_message)) = after_size.split_at_checked(size) else {
                break;
            };
            self.messages.push_back(message.to_vec());
            rest = after_message;
        }
        let used = self.incoming.len() - rest.len();
        self.incoming.drain(..used);
        Some(())
    }
}
