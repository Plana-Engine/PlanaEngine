//! The animations of a model: moves of its skeleton joints and weights of its morphs.

use std::collections::{BTreeSet, HashMap};

use crate::animation::cook_animation_data;
use crate::format::{
    AnimationChannelRecord, AssetKind, Interpolation, MAX_MORPH_TARGETS, NO_TARGET_NAME,
    TargetProperty, channel_flag,
};
use crate::gltf::{Accessor, AnimationChannel, Gltf, GltfAnimation, KeyInterpolation, Path3d};
use crate::gltf_cook::{GltfCookJob, decompose_trs};
use plana_asset::animation::AnimationClip;
use plana_core::error::Result;
use plana_core::math::{Mat4, Quat, Vec3, max};
use plana_core::uuid::Uuid;

struct ChannelSource<'a> {
    node: usize,
    times: &'a Accessor,
    values: &'a Accessor,
    interpolation: KeyInterpolation,
}

impl ChannelSource<'_> {
    fn is_cubic(&self) -> bool {
        self.interpolation == KeyInterpolation::CubicSpline
    }
    /// A cubic spline stores an in-tangent, the value and an out-tangent per key.
    fn values_per_key(&self) -> usize {
        if self.is_cubic() { 3 } else { 1 }
    }
    fn is_key_value(&self, element: usize) -> bool {
        !self.is_cubic() || element % 3 == 1
    }
    /// The cooked clip has no tangents, so a cubic spline is played as straight lines between its keys.
    fn cooked_interpolation(&self) -> Interpolation {
        if self.interpolation == KeyInterpolation::Step {
            Interpolation::Step
        } else {
            Interpolation::Linear
        }
    }
}

/// The nodes above a root joint are not in the cooked skeleton, so the joint's own keys take their transform.
struct AncestorTransform {
    matrix: Mat4,
    rotation: Quat,
    scale: Vec3,
}

fn sanitize_clip_identifier(raw_name: &str, fallback_index: usize) -> String {
    let keep = |character: char| match character {
        ' ' | '.' => Some('_'),
        '_' | '-' => Some(character),
        _ => character.is_ascii_alphanumeric().then_some(character),
    };
    let identifier: String = raw_name.chars().filter_map(keep).collect();
    if identifier.is_empty() {
        format!("clip_{fallback_index}")
    } else {
        identifier
    }
}

fn append_key_times(gltf: &Gltf, times: &Accessor, clip: &mut AnimationClip) {
    let mut latest = 0.0;
    gltf.visit(times, |_, [time]: [f32; 1]| {
        if time.is_finite() {
            latest = max(latest, time);
        }
        clip.keyframe_times.push(latest);
    });
    clip.duration_sec = max(clip.duration_sec, latest);
}

fn append_rotation_keys(
    gltf: &Gltf,
    source: &ChannelSource,
    above: Option<&AncestorTransform>,
    out: &mut Vec<f32>,
) {
    gltf.visit(source.values, |element, value: [f32; 4]| {
        if !source.is_key_value(element) {
            return;
        }
        let raw = Quat::from_array(value);
        let length_squared = raw.dot(raw);
        let is_rotation = length_squared.is_finite() && length_squared > 1e-8;
        let mut rotation = if is_rotation {
            raw.normalize()
        } else {
            Quat::IDENTITY
        };
        if let Some(above) = above {
            rotation = (above.rotation * rotation).normalize();
        }
        out.extend(rotation.to_array());
    });
}

fn append_vector_keys(
    gltf: &Gltf,
    source: &ChannelSource,
    is_scale: bool,
    above: Option<&AncestorTransform>,
    out: &mut Vec<f32>,
) {
    gltf.visit(source.values, |element, value: [f32; 3]| {
        if !source.is_key_value(element) {
            return;
        }
        let value = Vec3::from(value);
        let mut key = if value.is_finite() {
            value
        } else {
            Vec3::splat(if is_scale { 1.0 } else { 0.0 })
        };
        if let Some(above) = above {
            key = if is_scale {
                above.scale * key
            } else {
                (above.matrix * key.extend(1.0)).xyz()
            };
        }
        out.extend(key.to_array());
    });
}

fn find_channel_source<'a>(
    gltf: &'a Gltf,
    animation: &GltfAnimation,
    channel: &AnimationChannel,
) -> Option<ChannelSource<'a>> {
    let node = channel.node.filter(|&node| node < gltf.nodes.len())?;
    let sampler = animation.samplers.get(channel.sampler)?;
    let times = gltf.accessors.get(sampler.input)?;
    let values = gltf.accessors.get(sampler.output)?;
    let has_times = times.count > 0 && Gltf::is_shaped::<1>(times);
    has_times.then_some(ChannelSource {
        node,
        times,
        values,
        interpolation: sampler.interpolation,
    })
}

impl GltfCookJob<'_> {
    pub fn cook_animations(&mut self) -> Result<()> {
        let gltf = self.gltf;
        let mut used_ids: HashMap<String, u32> = HashMap::new();
        for (index, animation) in gltf.animations.iter().enumerate() {
            let wanted_id = sanitize_clip_identifier(&animation.name, index);
            let mut id = wanted_id.clone();
            while used_ids.contains_key(&id) {
                let copies = used_ids.entry(wanted_id.clone()).or_insert(0);
                *copies += 1;
                id = format!("{wanted_id}_{copies}");
            }
            used_ids.insert(id.clone(), 0);
            self.cook_animation(animation, &id)?;
        }
        Ok(())
    }

    fn cook_animation(&mut self, animation: &GltfAnimation, id: &str) -> Result<()> {
        let key = format!("{}/anim_{id}", self.prefix);
        let mut clip = AnimationClip {
            clip_name: if animation.name.is_empty() {
                id.to_owned()
            } else {
                animation.name.clone()
            },
            logical_path: key.clone(),
            ..AnimationClip::default()
        };
        if let Some(avatar) = &self.avatar {
            clip.source_avatar_path
                .clone_from(&self.summary.model.avatar);
            clip.source_hips_height_m = avatar.reference_hips_height_m;
        }
        self.warn_about_unplayed_nodes(animation, &key);
        for channel in &animation.channels {
            self.append_channel(animation, channel, &mut clip);
        }
        if clip.channels.is_empty() {
            return Ok(());
        }
        let cooked = cook_animation_data(&clip, Uuid::from_name(&key))?;
        self.save(&key, AssetKind::Animation, &cooked)?;
        self.summary.animations += 1;
        self.summary.model.animations.push(key);
        Ok(())
    }

    /// A cooked clip moves skeleton joints and morphs only.
    fn warn_about_unplayed_nodes(&self, animation: &GltfAnimation, clip_key: &str) {
        let joint_channels = animation
            .channels
            .iter()
            .filter(|channel| channel.path != Path3d::Weights);
        let unplayed: BTreeSet<&str> = joint_channels
            .filter_map(|channel| channel.node)
            .filter(|node| *node < self.node_names.len() && !self.node_to_joint.contains_key(node))
            .map(|node| self.node_names[node].as_str())
            .collect();
        if unplayed.is_empty() {
            return;
        }
        let names: Vec<String> = unplayed.iter().map(|name| format!("'{name}'")).collect();
        log::warn!(
            "Clip '{clip_key}' does not move {}: only joints of a skin can be animated, so skin the mesh to them",
            names.join(", ")
        );
    }

    fn append_channel(
        &self,
        animation: &GltfAnimation,
        channel: &AnimationChannel,
        clip: &mut AnimationClip,
    ) {
        let Some(source) = find_channel_source(self.gltf, animation, channel) else {
            log::warn!(
                "A channel of '{}' is left out: no node, sampler or key times",
                clip.logical_path
            );
            return;
        };
        match channel.path {
            Path3d::Weights => self.append_morph_channel(&source, clip),
            Path3d::Translation => {
                self.append_joint_channel(&source, TargetProperty::Translation, clip);
            }
            Path3d::Rotation => self.append_joint_channel(&source, TargetProperty::Rotation, clip),
            Path3d::Scale => self.append_joint_channel(&source, TargetProperty::Scale, clip),
        }
    }

    fn append_joint_channel(
        &self,
        source: &ChannelSource,
        property: TargetProperty,
        clip: &mut AnimationClip,
    ) {
        let gltf = self.gltf;
        let Some(&joint) = self.node_to_joint.get(&source.node) else {
            return;
        };
        let is_rotation = property == TargetProperty::Rotation;
        let is_shaped = if is_rotation {
            Gltf::is_shaped::<4>(source.values)
        } else {
            Gltf::is_shaped::<3>(source.values)
        };
        if source.values.count != source.times.count * source.values_per_key() || !is_shaped {
            log::warn!(
                "A channel of '{}' for node '{}' is left out: its values do not fit its {} key times",
                clip.logical_path,
                self.node_names[source.node],
                source.times.count
            );
            return;
        }
        let first_time_index = clip.keyframe_times.len() as u32;
        let first_value_index = clip.keyframe_values.len() as u32;
        append_key_times(gltf, source.times, clip);
        let above = self.root_ancestors.get(&source.node).map(|matrix| {
            let (_, rotation, scale) = decompose_trs(matrix);
            AncestorTransform {
                matrix: *matrix,
                rotation,
                scale,
            }
        });
        if is_rotation {
            append_rotation_keys(gltf, source, above.as_ref(), &mut clip.keyframe_values);
        } else {
            let is_scale = property == TargetProperty::Scale;
            append_vector_keys(
                gltf,
                source,
                is_scale,
                above.as_ref(),
                &mut clip.keyframe_values,
            );
        }
        let mut channel = AnimationChannelRecord {
            target_joint_index: joint,
            target_property: property,
            interpolation: source.cooked_interpolation(),
            sample_count: source.times.count as u32,
            first_time_index,
            first_value_index,
            value_arity: if is_rotation { 4 } else { 3 },
            ..AnimationChannelRecord::default()
        };
        if let Some(bone) = self
            .avatar
            .as_ref()
            .and_then(|avatar| avatar.bone_of_joint(joint))
        {
            channel.channel_flags |= channel_flag::HAS_HUMANOID_BONE;
            channel.humanoid_bone = bone as u8;
        }
        name_target(&mut channel, &self.node_names[source.node], clip);
        clip.channels.push(channel);
    }

    fn append_morph_channel(&self, source: &ChannelSource, clip: &mut AnimationClip) {
        let node_mesh = self.node_to_mesh[source.node];
        let Some(mesh) = usize::try_from(node_mesh)
            .ok()
            .and_then(|mesh| self.meshes.get(mesh))
        else {
            return;
        };
        let morph_count = mesh.morph_names.len();
        let key_count = source.times.count;
        if !(1..=MAX_MORPH_TARGETS as usize).contains(&morph_count)
            || !Gltf::is_shaped::<1>(source.values)
            || source.values.count != key_count * morph_count * source.values_per_key()
        {
            log::warn!(
                "A morph channel of '{}' for '{}' is left out: its values do not fit {morph_count} morphs (1 to 512)",
                clip.logical_path,
                mesh.logical_path
            );
            return;
        }
        let first_time_index = clip.keyframe_times.len() as u32;
        let first_value_index = clip.keyframe_values.len() as u32;
        append_key_times(self.gltf, source.times, clip);
        let mut weights = vec![0.0; source.values.count];
        self.gltf.visit(source.values, |index, [value]: [f32; 1]| {
            weights[index] = if value.is_finite() { value } else { 0.0 };
        });
        for key in 0..key_count {
            let row = if source.is_cubic() { key * 3 + 1 } else { key };
            clip.keyframe_values
                .extend_from_slice(&weights[row * morph_count..(row + 1) * morph_count]);
        }
        let mut channel = AnimationChannelRecord {
            target_joint_index: node_mesh as u32,
            target_property: TargetProperty::MorphWeights,
            interpolation: source.cooked_interpolation(),
            sample_count: key_count as u32,
            first_time_index,
            first_value_index,
            value_arity: morph_count as u16,
            ..AnimationChannelRecord::default()
        };
        name_target(&mut channel, &mesh.logical_path, clip);
        clip.channels.push(channel);
    }
}

fn name_target(channel: &mut AnimationChannelRecord, name: &str, clip: &mut AnimationClip) {
    channel.target_name_index = clip.register_target_name(name);
    if channel.target_name_index != NO_TARGET_NAME {
        channel.channel_flags |= channel_flag::HAS_TARGET_NAME;
    }
}
