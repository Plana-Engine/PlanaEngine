//! The clips of an FBX file.

use std::path::Path;

use ufbx::{
    AnimStack, Node, SceneRoot, evaluate_blend_weight, evaluate_transform, quat_fix_antipodal,
};

use crate::fbx::{FbxNodes, index_of, list_morphs, quat_array, scaled, vec3_array};
use crate::glb_writer::GlbWriter;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::path_text;

/// Below this a channel only repeats the rest pose, or its first key.
const SAME_VALUE: f64 = 1e-6;
const LONGEST_CLIP_SEC: f64 = 1800.0;

/// Values of one node over a clip, `WIDTH` numbers per key.
#[derive(Default)]
struct Track<const WIDTH: usize> {
    values: Vec<f32>,
    leaves_rest: bool,
    changes: bool,
}

impl<const WIDTH: usize> Track<WIDTH> {
    fn add(&mut self, value: [f64; WIDTH], rest: [f64; WIDTH]) {
        for index in 0..WIDTH {
            let key = value[index] as f32;
            self.leaves_rest = self.leaves_rest || (value[index] - rest[index]).abs() > SAME_VALUE;
            self.changes = self.changes
                || (self.values.len() >= WIDTH
                    && f64::from((key - self.values[index]).abs()) > SAME_VALUE);
            self.values.push(key);
        }
    }
}

/// Samples a clip at the file's own frame rate, where its keys usually are.
struct ClipWriter<'a> {
    nodes: &'a FbxNodes<'a>,
    stack: &'a AnimStack,
    glb: &'a mut GlbWriter,
    times: Vec<f32>,
    samplers: Json,
    channels: Json,
}

impl<'a> ClipWriter<'a> {
    fn new(nodes: &'a FbxNodes<'a>, stack: &'a AnimStack, glb: &'a mut GlbWriter) -> Self {
        let file_rate_hz = nodes.scene.settings.frames_per_second;
        let rate_hz = if file_rate_hz >= 1.0 {
            file_rate_hz.min(60.0)
        } else {
            30.0
        };
        let duration_sec = stack.time_end - stack.time_begin;
        let last_key = (duration_sec * rate_hz - SAME_VALUE).ceil() as usize;
        let times = (0..=last_key)
            .map(|key| (key as f64 / rate_hz).min(duration_sec) as f32)
            .collect();
        Self {
            nodes,
            stack,
            glb,
            times,
            samplers: Json::array(),
            channels: Json::array(),
        }
    }

    fn write(mut self, name: &str) {
        for node in &self.nodes.scene.nodes {
            if node.is_root {
                continue;
            }
            self.write_transform(node);
            if node.mesh.is_some() {
                self.write_morph_weights(node);
            }
        }
        if !self.channels.is_empty() {
            self.glb.append(
                "animations",
                json_object! { "name": name, "samplers": self.samplers, "channels": self.channels },
            );
        }
    }

    fn write_transform(&mut self, node: &Node) {
        let id = index_of(node);
        let parent = index_of(node.parent.as_ref().expect("only the root has none"));
        let parent_scale = self.nodes.rest_scale[parent];
        let scale_ratio = parent_scale / self.nodes.rest_scale[id];
        let rest = self.nodes.rest_local[id];
        let mut translation = Track::<3>::default();
        let mut rotation = Track::<4>::default();
        let mut scale = Track::<3>::default();
        let mut last_rotation = rest.rotation;
        for &time in &self.times {
            let time = self.stack.time_begin + f64::from(time);
            let local = evaluate_transform(&self.stack.anim, node, time);
            last_rotation = quat_fix_antipodal(local.rotation, last_rotation);
            translation.add(
                vec3_array(scaled(local.translation, parent_scale)),
                vec3_array(rest.translation),
            );
            rotation.add(quat_array(last_rotation), quat_array(rest.rotation));
            scale.add(
                vec3_array(scaled(local.scale, scale_ratio)),
                vec3_array(rest.scale),
            );
        }
        self.add_channel(node, "translation", "VEC3", &translation, 3, 1);
        self.add_channel(node, "rotation", "VEC4", &rotation, 4, 1);
        self.add_channel(node, "scale", "VEC3", &scale, 3, 1);
    }

    fn write_morph_weights(&mut self, node: &Node) {
        let morphs = node.mesh.as_deref().map(list_morphs).unwrap_or_default();
        let mut weights = Track::<1>::default();
        for &time in &self.times {
            let time = self.stack.time_begin + f64::from(time);
            for morph in &morphs {
                let weight = evaluate_blend_weight(&self.stack.anim, morph.channel, time);
                weights.add([weight], [morph.channel.weight]);
            }
        }
        // Keys of a mesh hold all its morphs, so comparing with the first one says nothing about change.
        weights.changes = true;
        self.add_channel(node, "weights", "SCALAR", &weights, 1, morphs.len());
    }

    fn add_channel<const WIDTH: usize>(
        &mut self,
        node: &Node,
        path: &str,
        shape: &str,
        keys: &Track<WIDTH>,
        values_per_element: usize,
        elements_per_key: usize,
    ) {
        if !keys.leaves_rest {
            return;
        }
        let key_count = if keys.changes { self.times.len() } else { 1 };
        let element_count = key_count * elements_per_key;
        let input = self
            .glb
            .add_floats("SCALAR", key_count, &self.times[..key_count]);
        let output = self.glb.add_floats(
            shape,
            element_count,
            &keys.values[..element_count * values_per_element],
        );
        self.channels.push(json_object! {
            "sampler": self.samplers.elements().len(),
            "target": json_object! { "node": node.element.typed_id - 1, "path": path },
        });
        self.samplers
            .push(json_object! { "input": input, "output": output, "interpolation": "LINEAR" });
    }
}

/// Blender writes Armature|Walk, and Armature|Walk|BaseLayer for a clip that it read from an FBX. A file of one clip is
/// named after the clip; Mixamo and Maya call every such clip the same.
fn clip_name_of(scene: &SceneRoot, stack: &AnimStack, file: &Path) -> String {
    let is_layer = |part: &&str| {
        let mut layers = stack.layers.iter();
        ["BaseLayer", "Layer0"].contains(part) || layers.any(|layer| *layer.element.name == **part)
    };
    let mut parts = stack.element.name.rsplit('|').peekable();
    let last = parts.next().unwrap_or_default();
    let name = if is_layer(&last) {
        parts.next().unwrap_or(last)
    } else {
        last
    };
    if scene.anim_stacks.len() == 1 && ["", "mixamo.com", "Take 001"].contains(&name) {
        return path_text(Path::new(file.file_stem().unwrap_or_default()));
    }
    name.to_owned()
}

pub fn write_animations(nodes: &FbxNodes, file: &Path, glb: &mut GlbWriter) {
    for clip in &nodes.scene.anim_stacks {
        let name = clip_name_of(nodes.scene, clip, file);
        let duration_sec = clip.time_end - clip.time_begin;
        if !(duration_sec > 0.0 && duration_sec <= LONGEST_CLIP_SEC) {
            log::warn!(
                "Clip '{name}' of '{}' is left out: it is {duration_sec} s long",
                path_text(file)
            );
            continue;
        }
        ClipWriter::new(nodes, clip, glb).write(&name);
    }
}
