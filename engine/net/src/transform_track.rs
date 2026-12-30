use std::collections::VecDeque;

use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::math::{Quat, WorldPosition};
use plana_world::components::Transform;

use crate::replicated_types::TransformPart;

/// A longer silence means that the entity stood still, not that it moved slowly.
const LONGEST_STEP_TICKS: f64 = 6.0;

enum PartValue {
    Position(WorldPosition),
    Rotation(Quat),
    TeleportSerial(u32),
    /// The places after it are relative to something else.
    NewParent,
}

struct ReceivedPart {
    packet_number: u32,
    tick: f64,
    value: PartValue,
}

struct Place {
    tick: f64,
    transform: Transform,
    starts_anew: bool,
}

/// How an entity moved on the machine that steers it. The places arrive unevenly, so they are shown a little later, at
/// the pace they were made.
#[derive(Default)]
pub struct TransformTrack {
    latest_packet: [u32; 3],
    not_yet_placed: Vec<ReceivedPart>,
    places: VecDeque<Place>,
}

impl TransformTrack {
    pub fn add(
        &mut self,
        part: TransformPart,
        precision: f64,
        value: &BitWriter,
        packet_number: u32,
        tick: u64,
    ) {
        let latest = &mut self.latest_packet[part as usize];
        if packet_number < *latest {
            return;
        }
        let reader = &mut BitReader::new(value.bytes());
        let read = match part {
            TransformPart::Position => Packed::unpack(reader, precision).map(PartValue::Position),
            TransformPart::Rotation => Packed::unpack(reader, precision).map(PartValue::Rotation),
            TransformPart::TeleportSerial => {
                Packed::unpack(reader, precision).map(PartValue::TeleportSerial)
            }
        };
        if let Some(value) = read {
            *latest = packet_number;
            self.not_yet_placed.push(ReceivedPart {
                packet_number,
                tick: tick as f64,
                value,
            });
        }
    }

    pub fn note_new_parent(&mut self, packet_number: u32, tick: u64) {
        self.not_yet_placed.push(ReceivedPart {
            packet_number,
            tick: tick as f64,
            value: PartValue::NewParent,
        });
    }

    /// Leaves what came after this packet.
    pub fn clear_until(&mut self, packet_number: u32) {
        self.places.clear();
        self.not_yet_placed
            .retain(|part| part.packet_number > packet_number);
    }

    fn place_at(&mut self, tick: f64, current: &Transform) -> &mut Place {
        let (last_tick, last) = self
            .places
            .back()
            .map_or((None, current), |last| (Some(last.tick), &last.transform));
        let last = last.clone();
        let mut push = |tick, transform| {
            self.places.push_back(Place {
                tick,
                transform,
                starts_anew: false,
            });
        };
        match last_tick {
            None => push(tick, last),
            Some(last_tick) if last_tick < tick => {
                if tick - last_tick > LONGEST_STEP_TICKS {
                    push(tick - LONGEST_STEP_TICKS, last.clone());
                }
                push(tick, last);
            }
            Some(_) => {}
        }
        let end = self.places.len() - 1;
        &mut self.places[end]
    }

    /// The tick of the sender whose place is shown now.
    pub fn advance(&mut self, tick: f64, current: &Transform) {
        for part in std::mem::take(&mut self.not_yet_placed) {
            let place = self.place_at(part.tick, current);
            match part.value {
                PartValue::Position(position) => place.transform.position = position,
                PartValue::Rotation(rotation) => place.transform.rotation = rotation,
                PartValue::TeleportSerial(serial) => place.transform.teleport_serial = serial,
                PartValue::NewParent => place.starts_anew = true,
            }
        }
        while self.places.get(1).is_some_and(|next| next.tick <= tick) {
            self.places.pop_front();
        }
    }

    /// Whether what came with this tick is shown now, with the place of the tick. An entity without places shows
    /// everything at once.
    pub fn has_reached(&self, tick: u64) -> bool {
        self.places
            .front()
            .is_none_or(|shown| shown.tick >= tick as f64)
    }

    /// The place at a tick of the sender. `None` when that is `current` already, or when nothing has come yet.
    pub fn shown(&self, tick: f64, current: &Transform) -> Option<Transform> {
        let from = self.places.front()?;
        let mut shown = from.transform.clone();
        if let Some(to) = self.places.get(1)
            && to.transform.teleport_serial == shown.teleport_serial
            && !to.starts_anew
        {
            let ratio = ((tick - from.tick) / (to.tick - from.tick)).clamp(0.0, 1.0);
            let step = to.transform.position.offset_from(shown.position);
            shown.position = shown.position + step * ratio;
            shown.rotation = shown
                .rotation
                .slerp(to.transform.rotation, ratio as f32)
                .normalize();
        }
        shown.scale = current.scale;
        (shown != *current).then_some(shown)
    }
}
