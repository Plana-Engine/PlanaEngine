//! Builds a binary glTF file in memory: buffer views and accessors go through here, everything else is written into
//! `root` by the caller.

use plana_core::json::Json;
use plana_core::json_object;

const COMPONENT_F32: u32 = 5126;
const COMPONENT_U32: u32 = 5125;
const COMPONENT_U16: u32 = 5123;
const GLB_MAGIC: u32 = 0x4654_6C67;
const GLB_VERSION: u32 = 2;
const JSON_CHUNK: u32 = 0x4E4F_534A;
const BINARY_CHUNK: u32 = 0x004E_4942;

pub struct GlbWriter {
    pub root: Json,
    binary: Vec<u8>,
}

impl Default for GlbWriter {
    fn default() -> Self {
        Self {
            root: json_object! { "asset": json_object! { "version": "2.0" } },
            binary: Vec::new(),
        }
    }
}

impl GlbWriter {
    /// Appends to an array of the root and returns the element's index.
    pub fn append(&mut self, name: &str, element: Json) -> u32 {
        let elements = self.root.entry(name);
        if !elements.is_array() {
            *elements = Json::array();
        }
        elements.push(element);
        (elements.elements().len() - 1) as u32
    }

    pub fn add_buffer_view(&mut self, bytes: &[u8]) -> u32 {
        self.binary.resize(self.binary.len().next_multiple_of(4), 0);
        let offset = self.binary.len();
        self.binary.extend_from_slice(bytes);
        self.append(
            "bufferViews",
            json_object! { "buffer": 0, "byteOffset": offset, "byteLength": bytes.len() },
        )
    }

    fn add_accessor(
        &mut self,
        bytes: &[u8],
        component_type: u32,
        shape: &str,
        count: usize,
    ) -> u32 {
        let view = self.add_buffer_view(bytes);
        self.append(
            "accessors",
            json_object! { "bufferView": view, "componentType": component_type, "type": shape, "count": count },
        )
    }

    pub fn add_floats(&mut self, shape: &str, count: usize, values: &[f32]) -> u32 {
        self.add_accessor(bytemuck::cast_slice(values), COMPONENT_F32, shape, count)
    }

    pub fn add_indices(&mut self, indices: &[u32]) -> u32 {
        self.add_accessor(
            bytemuck::cast_slice(indices),
            COMPONENT_U32,
            "SCALAR",
            indices.len(),
        )
    }

    pub fn add_joints(&mut self, joints: &[[u16; 4]]) -> u32 {
        self.add_accessor(
            bytemuck::cast_slice(joints),
            COMPONENT_U16,
            "VEC4",
            joints.len(),
        )
    }

    pub fn finish(mut self) -> Vec<u8> {
        self.binary.resize(self.binary.len().next_multiple_of(4), 0);
        if !self.binary.is_empty() {
            let buffer = json_object! { "byteLength": self.binary.len() };
            self.append("buffers", buffer);
        }
        let mut text = self.root.to_canonical_text().into_bytes();
        text.resize(text.len().next_multiple_of(4), b' ');
        let binary_bytes = if self.binary.is_empty() {
            0
        } else {
            8 + self.binary.len()
        };
        let total = 12 + 8 + text.len() + binary_bytes;
        let mut glb = Vec::with_capacity(total);
        for word in [
            GLB_MAGIC,
            GLB_VERSION,
            total as u32,
            text.len() as u32,
            JSON_CHUNK,
        ] {
            glb.extend_from_slice(&word.to_le_bytes());
        }
        glb.extend_from_slice(&text);
        if !self.binary.is_empty() {
            glb.extend_from_slice(&(self.binary.len() as u32).to_le_bytes());
            glb.extend_from_slice(&BINARY_CHUNK.to_le_bytes());
            glb.extend_from_slice(&self.binary);
        }
        glb
    }
}
