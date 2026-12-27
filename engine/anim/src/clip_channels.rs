//! Reading the keys of a clip.

use plana_asset::animation::{AnimationClip, numbers_per_key};
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty, channel_flag};
use plana_core::math::mix;

/// Two keys, and how far the time is from one to the other.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct KeySegment {
    pub from: usize,
    pub to: usize,
    pub alpha: f32,
}

impl KeySegment {
    pub fn find(times: &[f32], time_sec: f32, interpolation: Interpolation) -> Self {
        let last = times.len().saturating_sub(1);
        if last == 0 || time_sec <= times[0] {
            return Self::default();
        }
        if time_sec >= times[last] {
            return Self {
                from: last,
                to: last,
                alpha: 0.0,
            };
        }
        let to = times
            .partition_point(|&key_sec| key_sec <= time_sec)
            .clamp(1, last);
        let from = to - 1;
        let span_sec = times[to] - times[from];
        let is_blended = interpolation != Interpolation::Step && span_sec > 1e-6;
        Self {
            from,
            to,
            alpha: if is_blended {
                ((time_sec - times[from]) / span_sec).clamp(0.0, 1.0)
            } else {
                0.0
            },
        }
    }
}

/// The keys of one channel of a clip.
#[derive(Clone, Copy, Debug)]
pub struct ChannelKeys<'a> {
    pub times: &'a [f32],
    pub values: &'a [f32],
    pub values_per_key: usize,
    pub interpolation: Interpolation,
}

impl<'a> ChannelKeys<'a> {
    /// None for a channel without keys, or when the clip does not hold all of them.
    pub fn new(clip: &'a AnimationClip, channel: &AnimationChannelRecord) -> Option<Self> {
        let values_per_key = numbers_per_key(channel)? as usize;
        let count = channel.sample_count as usize;
        let first_time = channel.first_time_index as usize;
        let first_value = channel.first_value_index as usize;
        let times = clip.keyframe_times.get(first_time..first_time + count)?;
        let values = clip
            .keyframe_values
            .get(first_value..first_value + count * values_per_key)?;
        (!values.is_empty()).then_some(Self {
            times,
            values,
            values_per_key,
            interpolation: channel.interpolation,
        })
    }

    pub fn key(&self, index: usize) -> &'a [f32] {
        &self.values[index * self.values_per_key..][..self.values_per_key]
    }

    /// Each value of the channel at a time, blended in a straight line.
    pub fn sample(&self, time_sec: f32) -> impl Iterator<Item = f32> + use<'a> {
        let segment = KeySegment::find(self.times, time_sec, self.interpolation);
        let (from, to) = (self.key(segment.from), self.key(segment.to));
        from.iter()
            .zip(to)
            .map(move |(&from, &to)| from + (to - from) * segment.alpha)
    }

    /// None for a channel of keys with another number of values.
    pub fn sample_array<const N: usize>(&self, time_sec: f32) -> Option<[f32; N]> {
        let mut values = self.sample(time_sec);
        (self.values_per_key == N).then(|| std::array::from_fn(|_| values.next().unwrap_or(0.0)))
    }
}

/// Where in the clip a time is that may lie past its end.
pub fn clip_time_sec(clip: &AnimationClip, time_sec: f32, looping: bool) -> f32 {
    if clip.duration_sec <= 1e-5 {
        0.0
    } else if looping {
        let in_loop = time_sec % clip.duration_sec;
        if in_loop < 0.0 {
            in_loop + clip.duration_sec
        } else {
            in_loop
        }
    } else {
        time_sec.clamp(0.0, clip.duration_sec)
    }
}

/// The same moment of a looping clip a whole number of clip lengths earlier, where an f32 still holds each tick exactly.
pub fn precise_loop_time_sec(time_sec: f32, clip_duration_sec: f32) -> f32 {
    const MAX_PRECISE_SEC: f32 = 3600.0;
    if time_sec.abs() > MAX_PRECISE_SEC && clip_duration_sec > 0.0 {
        time_sec % clip_duration_sec
    } else {
        time_sec
    }
}

pub fn target_name<'a>(
    clip: &'a AnimationClip,
    channel: &AnimationChannelRecord,
) -> Option<&'a str> {
    let has_name = channel.channel_flags & channel_flag::HAS_TARGET_NAME != 0;
    let name = clip
        .channel_target_names
        .get(usize::from(channel.target_name_index))
        .filter(|_| has_name);
    name.map(String::as_str)
}

/// The first channel of that property, for one target when `name` is given.
pub fn find_channel<'a>(
    clip: &'a AnimationClip,
    property: TargetProperty,
    name: Option<&str>,
) -> Option<&'a AnimationChannelRecord> {
    clip.channels.iter().find(|channel| {
        channel.target_property == property
            && name.is_none_or(|name| target_name(clip, channel) == Some(name))
    })
}

/// How many cuts of the clip lie after `from_sec` and up to `to_sec`.
pub fn count_cuts_crossed(clip: &AnimationClip, from_sec: f32, to_sec: f32) -> usize {
    clip.cut_times
        .iter()
        .filter(|&&cut_sec| cut_sec > from_sec && cut_sec <= to_sec)
        .count()
}

/// The keys around a time for a curve through four of them.
#[derive(Clone, Copy, Debug)]
pub(crate) struct CurveKeys {
    before: usize,
    from: usize,
    to: usize,
    after: usize,
    // How long the spans before and after this one are, in lengths of this one.
    span_before: f32,
    span_after: f32,
    alpha: f32,
    is_curved: bool,
}

const MIN_CURVE_KEY_SPACING_SEC: f32 = 1.0 / 45.0;
const MAX_CURVE_KEY_SPACING_SEC: f32 = 1.0 / 20.0;

impl CurveKeys {
    /// A key without a neighbour, or with one at its own time (a cut), counts as its own neighbour one span away.
    pub fn find(times: &[f32], time_sec: f32, interpolation: Interpolation) -> Self {
        let KeySegment { from, to, alpha } = KeySegment::find(times, time_sec, interpolation);
        let span_sec = times[to] - times[from];
        let mut keys = Self {
            before: from,
            from,
            to,
            after: to,
            span_before: 1.0,
            span_after: 1.0,
            alpha,
            is_curved: interpolation == Interpolation::Linear
                && to > from
                && span_sec > MIN_CURVE_KEY_SPACING_SEC
                && span_sec <= MAX_CURVE_KEY_SPACING_SEC,
        };
        if !keys.is_curved {
            return keys;
        }
        if from > 0 && times[from] > times[from - 1] {
            keys.before = from - 1;
            keys.span_before = (times[from] - times[from - 1]) / span_sec;
        }
        if to + 1 < times.len() && times[to + 1] > times[to] {
            keys.after = to + 1;
            keys.span_after = (times[to + 1] - times[to]) / span_sec;
        }
        keys
    }

    /// Catmull-Rom through four keys, each at its own time: between two far neighbours a short span stays nearly
    /// straight.
    fn curve<const N: usize>(&self, [before, from, to, after]: [[f32; N]; 4]) -> [f32; N] {
        let (t, t2, t3) = (
            self.alpha,
            self.alpha * self.alpha,
            self.alpha * self.alpha * self.alpha,
        );
        std::array::from_fn(|index| {
            let step = to[index] - from[index];
            let leave_from = ((from[index] - before[index]) / self.span_before
                + step * self.span_before)
                / (self.span_before + 1.0);
            let reach_to = (step * self.span_after + (after[index] - to[index]) / self.span_after)
                / (1.0 + self.span_after);
            from[index]
                + leave_from * (t3 - 2.0 * t2 + t)
                + step * (3.0 * t2 - 2.0 * t3)
                + reach_to * (t3 - t2)
        })
    }

    pub fn point(&self, keys: &ChannelKeys) -> [f32; 3] {
        let read = |index: usize| -> [f32; 3] { std::array::from_fn(|axis| keys.key(index)[axis]) };
        if self.is_curved {
            self.curve([self.before, self.from, self.to, self.after].map(read))
        } else {
            let (from, to) = (read(self.from), read(self.to));
            std::array::from_fn(|axis| mix(from[axis], to[axis], self.alpha))
        }
    }

    pub fn rotation(&self, keys: &ChannelKeys) -> plana_core::math::Quat {
        use plana_core::math::{Quat, normalize_or_identity, slerp_shortest};
        let read = |index: usize| {
            normalize_or_identity(Quat::from_array(std::array::from_fn(|axis| {
                keys.key(index)[axis]
            })))
        };
        let (from, to) = (read(self.from), read(self.to));
        if !self.is_curved {
            return slerp_shortest(from, to, self.alpha);
        }
        let next_to = |rotation: Quat, neighbour: Quat| {
            if rotation.dot(neighbour) < 0.0 {
                -rotation
            } else {
                rotation
            }
        };
        let to = next_to(to, from);
        let before = next_to(read(self.before), from);
        let after = next_to(read(self.after), to);
        normalize_or_identity(Quat::from_array(
            self.curve([before, from, to, after].map(|value| value.to_array())),
        ))
    }
}
