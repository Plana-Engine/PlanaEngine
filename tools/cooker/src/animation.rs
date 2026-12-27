//! The cooked file of an animation clip.

use crate::format::{self, AnimationHeader, AssetKind, Chunk, Cooked, chunk};
use plana_asset::animation::AnimationClip;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::max;
use plana_core::uuid::Uuid;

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
    let mut meta = json_object! { "ClipName": &clip.clip_name };
    if !clip.source_avatar_path.is_empty() {
        meta.set("SourceAvatar", &clip.source_avatar_path);
    }
    if clip.source_hips_height_m > 0.0 {
        meta.set("SourceHipsHeightM", clip.source_hips_height_m);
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
