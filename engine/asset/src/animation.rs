//! An animation clip as it is loaded.

use crate::format::{
    AnimationChannelRecord, AnimationHeader, AssetKind, CAMERA_ORBIT_ARITY, Container,
    ENTITY_FIELD_MAX_ARITY, MAX_MORPH_TARGETS, NO_TARGET_NAME, TargetProperty, chunk,
};
use crate::metadata::{all_finite, read_metadata, read_string_list};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::uuid::Uuid;

#[derive(Clone, Debug, Default)]
pub struct AnimationClip {
    pub logical_path: String,
    pub clip_name: String,
    pub source_avatar_path: Option<String>,
    /// `None` for one that was not read from a cooked file.
    pub content_hash: Option<Uuid>,
    pub duration_sec: f32,
    pub source_hips_height_m: f32,
    pub channels: Vec<AnimationChannelRecord>,
    pub channel_target_names: Vec<String>,
    pub keyframe_times: Vec<f32>,
    pub keyframe_values: Vec<f32>,
    pub cut_times: Vec<f32>,
}

/// How many numbers one key of the channel has; none for a channel that no clip can have.
pub fn numbers_per_key(channel: &AnimationChannelRecord) -> Option<u32> {
    let own_up_to =
        |most: u32| Some(u32::from(channel.value_arity)).filter(|arity| (1..=most).contains(arity));
    match channel.target_property {
        TargetProperty::Translation | TargetProperty::Scale => Some(3),
        TargetProperty::Rotation => Some(4),
        TargetProperty::MorphWeights => own_up_to(MAX_MORPH_TARGETS),
        TargetProperty::CameraOrbit => Some(CAMERA_ORBIT_ARITY.into()),
        TargetProperty::EntityField => own_up_to(ENTITY_FIELD_MAX_ARITY.into()),
        TargetProperty::IkEnabled => Some(1),
    }
}

impl AnimationClip {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Animation])?;
        let header: AnimationHeader = container.record(chunk::ANIMATION_HEADER)?;
        if !(header.duration_sec.is_finite() && header.duration_sec >= 0.0) {
            bail!("the duration is not a finite, non-negative time");
        }
        let mut clip = Self {
            logical_path: logical_path.to_owned(),
            content_hash: Some(container.content_hash()),
            duration_sec: header.duration_sec,
            channels: container.array(chunk::ANIMATION_CHANNELS, header.channel_count.into())?,
            keyframe_times: container
                .array(chunk::ANIMATION_TIMES, header.total_time_float_count.into())?,
            keyframe_values: container.array(
                chunk::ANIMATION_VALUES,
                header.total_value_float_count.into(),
            )?,
            cut_times: container.optional_array(chunk::ANIMATION_CUTS)?,
            ..Self::default()
        };
        if !all_finite(&clip.keyframe_times) || !all_finite(&clip.keyframe_values) {
            bail!("a key time or value is not finite");
        }
        if !all_finite(&clip.cut_times) || !clip.cut_times.is_sorted() {
            bail!("the cut times are not finite and in order");
        }
        clip.check_channels()?;
        let has_content = |bytes: &&[u8]| !bytes.is_empty();
        if let Some(names) = container
            .chunk(chunk::ANIMATION_JOINT_NAMES)
            .filter(has_content)
        {
            clip.channel_target_names = read_string_list(names, "ChannelTargets")?;
        }
        if let Some(meta) = container.chunk(chunk::JSON_METADATA).filter(has_content) {
            read_metadata(meta, |meta| {
                clip.clip_name = meta.get_or_default("clip_name")?;
                clip.source_avatar_path = meta
                    .get("source_avatar")?
                    .filter(|path: &String| !path.is_empty());
                clip.source_hips_height_m = meta.get_or("source_hips_height_m", 0.0_f32)?.max(0.0);
                Ok(())
            })?;
        }
        Ok(clip)
    }

    fn check_channels(&self) -> Result<()> {
        for (index, channel) in self.channels.iter().enumerate() {
            let samples = channel.sample_count as usize;
            let first_time = channel.first_time_index as usize;
            let times = self
                .keyframe_times
                .get(first_time..first_time.saturating_add(samples));
            let has_values = numbers_per_key(channel).is_some_and(|per_key| {
                let last_value = u64::from(channel.first_value_index)
                    + u64::from(channel.sample_count) * u64::from(per_key);
                last_value <= self.keyframe_values.len() as u64
            });
            let Some(times) = times.filter(|_| has_values) else {
                bail!("channel {index} has a bad target, arity or key range");
            };
            if !times.is_sorted() {
                bail!("channel {index} has keys out of time order");
            }
        }
        Ok(())
    }

    /// The index of a channel's target name, added once.
    pub fn register_target_name(&mut self, name: &str) -> u16 {
        if name.is_empty() {
            return NO_TARGET_NAME;
        }
        let known = self
            .channel_target_names
            .iter()
            .position(|known| known == name);
        let index = known.unwrap_or(self.channel_target_names.len());
        if index >= usize::from(NO_TARGET_NAME) {
            return NO_TARGET_NAME;
        }
        if known.is_none() {
            self.channel_target_names.push(name.to_owned());
        }
        index as u16
    }
}
