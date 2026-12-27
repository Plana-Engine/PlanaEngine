//! Cooked sounds: Opus packets in an asset container.

use std::ops::Range;

use opus::{Channels, Decoder};
use plana_asset::format::{
    AUDIO_ENCODING_RAW_OPUS, AssetKind, AudioHeader, CONTAINER_MAGIC, Container, chunk,
};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};

use crate::Frame;

/// The longest packet of Opus, 120 ms.
const MAX_FRAMES_PER_PACKET: u32 = 5760;
const LENGTH_BYTES: usize = 2;

pub struct OpusPackets {
    bytes: Vec<u8>,
    packets: Vec<Range<usize>>,
    channels: usize,
    frames_per_packet: u64,
    /// What the encoder put before the first frame of the sound.
    pre_skip: u64,
    /// How far before its target a seek starts, so that the decoder has settled there.
    pre_roll_frames: u64,
    pub frame_count: u64,
}

pub fn is_container(bytes: &[u8]) -> bool {
    bytes.starts_with(&CONTAINER_MAGIC.to_le_bytes())
}

/// Each packet is stored as its length, then its bytes.
fn list_packets(chunk: Range<usize>, bytes: &[u8], count: u32) -> Result<Vec<Range<usize>>> {
    let mut packets = Vec::with_capacity(count as usize);
    let mut at = chunk.start;
    for packet in 0..count {
        let length = bytes[at..chunk.end]
            .first_chunk::<LENGTH_BYTES>()
            .map(|length| usize::from(u16::from_le_bytes(*length)));
        let begin = at + LENGTH_BYTES;
        let Some(end) = length
            .map(|length| begin + length)
            .filter(|&end| end <= chunk.end)
        else {
            bail!(".paudio packet {packet} runs past the packet chunk");
        };
        packets.push(begin..end);
        at = end;
    }
    Ok(packets)
}

impl OpusPackets {
    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        let container =
            Container::open(&bytes, &[AssetKind::Audio]).context("not a .paudio container")?;
        let header: AudioHeader = container.record(chunk::AUDIO_HEADER)?;
        let entry = container
            .chunks
            .iter()
            .find(|entry| entry.chunk_id == chunk::AUDIO_PACKETS);
        let Some((entry, payload)) =
            entry.and_then(|entry| Some((entry, container.payload(entry)?)))
        else {
            bail!(".paudio container is missing its header or packets");
        };
        let (frames_per_packet, packet_count) = (entry.param0, entry.param1);
        if header.encoding_kind != AUDIO_ENCODING_RAW_OPUS
            || header.sample_rate_hz != AUDIO_SAMPLE_RATE_HZ
            || !(1..=2).contains(&header.channel_count)
            || !(1..=MAX_FRAMES_PER_PACKET).contains(&frames_per_packet)
        {
            bail!(
                "unsupported .paudio stream (encoding {}, {} Hz, {} channels, {frames_per_packet} frames per packet)",
                header.encoding_kind,
                header.sample_rate_hz,
                header.channel_count
            );
        }
        if packet_count as usize > payload.len() / LENGTH_BYTES {
            bail!(
                ".paudio claims {packet_count} packets in {} bytes",
                payload.len()
            );
        }
        let frames_per_packet = u64::from(frames_per_packet);
        let pre_skip = u64::from(header.pre_skip_samples);
        let encoded_frames = u64::from(packet_count) * frames_per_packet;
        if header.total_frames > encoded_frames.saturating_sub(pre_skip) {
            bail!(
                ".paudio claims {} frames in {packet_count} packets",
                header.total_frames
            );
        }
        let begin = entry.offset_bytes as usize;
        let packets = list_packets(begin..begin + payload.len(), &bytes, packet_count)?;
        Ok(Self {
            packets,
            bytes,
            channels: usize::from(header.channel_count),
            frames_per_packet,
            pre_skip,
            pre_roll_frames: u64::from(header.pre_roll_ms) * u64::from(AUDIO_SAMPLE_RATE_HZ / 1000),
            frame_count: header.total_frames,
        })
    }
}

/// Where a stream is in the packets.
pub struct OpusReader {
    decoder: Decoder,
    next_packet: usize,
    /// The samples of the last packet, and which of its frames were not read yet.
    decoded: Vec<f32>,
    pending: Range<usize>,
}

impl OpusReader {
    pub fn new(packets: &OpusPackets) -> Result<Self> {
        let channels = match packets.channels {
            1 => Channels::Mono,
            _ => Channels::Stereo,
        };
        let decoder = Decoder::new(AUDIO_SAMPLE_RATE_HZ, channels).map_err(|error| {
            Error::new(
                ErrorCode::Internal,
                format!("the Opus decoder did not start: {error}"),
            )
        })?;
        Ok(Self {
            decoder,
            next_packet: 0,
            decoded: vec![0.0; packets.frames_per_packet as usize * packets.channels],
            pending: 0..0,
        })
    }

    pub fn seek(&mut self, packets: &OpusPackets, frame: u64) -> Result<()> {
        let start = (frame + packets.pre_skip).saturating_sub(packets.pre_roll_frames);
        self.next_packet = (start / packets.frames_per_packet) as usize;
        self.pending = 0..0;
        self.decoder.reset_state().map_err(|error| {
            Error::new(
                ErrorCode::Internal,
                format!("the Opus decoder did not reset: {error}"),
            )
        })
    }

    /// Fills `out` with the frames from `cursor` on and gives how many there were.
    pub fn read(&mut self, packets: &OpusPackets, cursor: u64, out: &mut [Frame]) -> usize {
        let mut done = 0;
        while done < out.len() {
            if self.pending.is_empty() && !self.decode_next(packets, cursor + done as u64) {
                break;
            }
            let count = self.pending.len().min(out.len() - done);
            let from = self.pending.start * packets.channels;
            let samples = self.decoded[from..].chunks_exact(packets.channels);
            for (frame, samples) in out[done..done + count].iter_mut().zip(samples) {
                *frame = [samples[0], samples[packets.channels - 1]];
            }
            self.pending.start += count;
            done += count;
        }
        done
    }

    /// `cursor` is the frame that is read next; what a packet holds before it is dropped.
    fn decode_next(&mut self, packets: &OpusPackets, cursor: u64) -> bool {
        let Some(packet) = packets.packets.get(self.next_packet) else {
            return false;
        };
        let bytes = &packets.bytes[packet.clone()];
        let decoded = self.decoder.decode_float(bytes, &mut self.decoded, false);
        let frames = decoded.unwrap_or_else(|_| {
            // A damaged packet is heard as silence.
            self.decoded.fill(0.0);
            packets.frames_per_packet as usize
        });
        let packet_start = self.next_packet as u64 * packets.frames_per_packet;
        let skipped = (cursor + packets.pre_skip).saturating_sub(packet_start);
        self.pending = frames.min(skipped as usize)..frames;
        self.next_packet += 1;
        true
    }
}
