//! An animation clip and its cooked file.

use crate::format::{
    self, AnimationChannelRecord, AnimationHeader, AssetKind, Chunk, Cooked, chunk,
};
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::max;
use plana_core::uuid::Uuid;

/// Marks a channel without a target name.
pub const NO_TARGET_NAME: u16 = 0xFFFF;
const MAX_TARGET_NAMES: usize = 65534;

#[derive(Clone, Default)]
pub struct AnimationClip {
    pub logical_path: String,
    pub clip_name: String,
    pub source_avatar_path: String,
    pub duration_sec: f32,
    pub source_hips_height_m: f32,
    pub channels: Vec<AnimationChannelRecord>,
    pub channel_target_names: Vec<String>,
    pub keyframe_times: Vec<f32>,
    pub keyframe_values: Vec<f32>,
    pub cut_times: Vec<f32>,
}

impl AnimationClip {
    /// The index of a channel's target name, added once.
    pub fn register_target_name(&mut self, name: &str) -> u16 {
        if name.is_empty() {
            return NO_TARGET_NAME;
        }
        if let Some(index) = self
            .channel_target_names
            .iter()
            .position(|known| known == name)
        {
            return index as u16;
        }
        if self.channel_target_names.len() >= MAX_TARGET_NAMES {
            return NO_TARGET_NAME;
        }
        self.channel_target_names.push(name.to_owned());
        (self.channel_target_names.len() - 1) as u16
    }
}

pub fn cook_animation_data(clip: &AnimationClip, source_hash: Uuid) -> Result<Cooked> {
    if clip.channels.is_empty() || clip.keyframe_times.is_empty() || clip.keyframe_values.is_empty()
    {
        bail!("Animation clip has empty channels or keyframes");
    }
    let header = AnimationHeader {
        duration_sec: max(0.0, clip.duration_sec),
        channel_count: clip.channels.len() as u32,
        total_time_float_count: clip.keyframe_times.len() as u32,
        total_value_float_count: clip.keyframe_values.len() as u32,
    };
    let mut meta = json_object! { "clip_name": &clip.clip_name };
    if !clip.source_avatar_path.is_empty() {
        meta.set("source_avatar", &clip.source_avatar_path);
    }
    if clip.source_hips_height_m > 0.0 {
        meta.set("source_hips_height_m", clip.source_hips_height_m);
    }
    let meta = meta.to_compact_text();
    let names = Json::from(clip.channel_target_names.clone()).to_compact_text();
    let mut chunks = vec![
        Chunk::new(chunk::ANIMATION_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(
            chunk::ANIMATION_CHANNELS,
            bytemuck::cast_slice(&clip.channels),
        ),
        Chunk::new(
            chunk::ANIMATION_TIMES,
            bytemuck::cast_slice(&clip.keyframe_times),
        ),
        Chunk::new(
            chunk::ANIMATION_VALUES,
            bytemuck::cast_slice(&clip.keyframe_values),
        ),
    ];
    if !clip.cut_times.is_empty() {
        chunks.push(Chunk::new(
            chunk::ANIMATION_CUTS,
            bytemuck::cast_slice(&clip.cut_times),
        ));
    }
    if !clip.channel_target_names.is_empty() {
        chunks.push(Chunk::new(chunk::ANIMATION_JOINT_NAMES, names.as_bytes()));
    }
    chunks.push(Chunk::new(chunk::JSON_METADATA, meta.as_bytes()));
    format::serialize_container(AssetKind::Animation, source_hash, &chunks)
        .context("animation container")
}
