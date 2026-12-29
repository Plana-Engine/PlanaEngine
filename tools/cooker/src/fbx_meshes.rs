//! The meshes of an FBX file: one glTF mesh per node that has one, attached to that node.

use ufbx::{
    BlendShape, Matrix, Mesh, MeshPart, Node, SkinDeformer, Vec2, Vec3, VertexStream,
    get_blend_shape_offset_index, matrix_determinant, matrix_for_normals, matrix_mul,
    transform_direction, transform_position, vec3_normalize,
};

use crate::fbx::{FbxMorph, FbxNodes, index_of, list_morphs, scaled};
use crate::glb_writer::GlbWriter;
use plana_core::json::Json;
use plana_core::json_object;

const INFLUENCES_PER_VERTEX: usize = 4;

/// A mesh vertex in the rest pose: where it is, and what moves it.
#[derive(Clone, Default)]
struct RestVertex {
    geometry_to_rest: Matrix,
    normal_to_rest: Matrix,
    joints: [u16; INFLUENCES_PER_VERTEX],
    weights: [f32; INFLUENCES_PER_VERTEX],
}

/// Has no padding, so that the same values are the same bytes.
#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Corner {
    normal: [f32; 3],
    uv0: [f32; 2],
    uv1: [f32; 2],
    color: [f32; 4],
    vertex: u32,
}

fn to_floats(value: Vec3) -> [f32; 3] {
    [value.x as f32, value.y as f32, value.z as f32]
}

/// FBX puts V = 0 at the bottom of the image, glTF at the top.
fn to_gltf_uv(uv: Vec2) -> [f32; 2] {
    [uv.x as f32, (1.0 - uv.y) as f32]
}

fn make_rigid_vertex(geometry_to_rest: Matrix, joint: u32) -> RestVertex {
    RestVertex {
        geometry_to_rest,
        normal_to_rest: matrix_for_normals(&geometry_to_rest),
        joints: [joint as u16, 0, 0, 0],
        weights: [1.0, 0.0, 0.0, 0.0],
    }
}

fn add_share(sum: &mut Matrix, share: f64, matrix: &Matrix) {
    sum.m00 += share * matrix.m00;
    sum.m10 += share * matrix.m10;
    sum.m20 += share * matrix.m20;
    sum.m01 += share * matrix.m01;
    sum.m11 += share * matrix.m11;
    sum.m21 += share * matrix.m21;
    sum.m02 += share * matrix.m02;
    sum.m12 += share * matrix.m12;
    sum.m22 += share * matrix.m22;
    sum.m03 += share * matrix.m03;
    sum.m13 += share * matrix.m13;
    sum.m23 += share * matrix.m23;
}

/// The skin's own bind may differ from the skeleton's one rest pose; blending each joint's placement covers both.
fn place_skinned_vertex(
    nodes: &FbxNodes,
    skin: &SkinDeformer,
    vertex: usize,
    rigid: &RestVertex,
) -> RestVertex {
    let Some(source) = skin.vertices.get(vertex) else {
        return rigid.clone();
    };
    let count = (source.num_weights as usize).min(INFLUENCES_PER_VERTEX);
    let weight_at = |index: usize| &skin.weights[source.weight_begin as usize + index];
    let mut total = 0.0;
    for index in 0..count {
        total += weight_at(index).weight;
    }
    if total <= 0.0 {
        return rigid.clone();
    }
    let mut out = RestVertex::default();
    for index in 0..count {
        let weight = weight_at(index);
        let cluster = &skin.clusters[weight.cluster_index as usize];
        let bone = index_of(cluster.bone_node.as_ref().expect("a cluster has a bone"));
        let share = weight.weight / total;
        let to_rest = matrix_mul(&nodes.rest_world[bone], &cluster.geometry_to_bone);
        add_share(&mut out.geometry_to_rest, share, &to_rest);
        out.joints[index] = nodes.joint_of_node[bone] as u16;
        out.weights[index] = share as f32;
    }
    out.normal_to_rest = matrix_for_normals(&out.geometry_to_rest);
    out
}

/// Keeps one of each group of corners whose bytes are the same, and says which one each corner was.
fn join_same_corners(corners: &mut Vec<Corner>) -> Vec<u32> {
    let mut indices = vec![0; corners.len()];
    let mut streams = [VertexStream::new(corners)];
    let count = ufbx::generate_indices(&mut streams, &mut indices, ufbx::AllocatorOpts::default());
    corners.truncate(count.expect("there is one index for each corner"));
    indices
}

struct MeshWriter<'a> {
    node: &'a Node,
    mesh: &'a Mesh,
    glb: &'a mut GlbWriter,
    morphs: Vec<FbxMorph<'a>>,
    vertices: Vec<RestVertex>,
    is_skinned: bool,
}

impl<'a> MeshWriter<'a> {
    fn new(nodes: &FbxNodes, node: &'a Node, mesh: &'a Mesh, glb: &'a mut GlbWriter) -> Self {
        let mut joint = Some(node);
        while let Some(candidate) = joint
            && !nodes.is_joint[index_of(candidate)]
        {
            joint = candidate.parent.as_deref();
        }
        let skin = mesh.skin_deformers.first();
        let is_skinned = joint.is_some() || skin.is_some();

        // A mesh hanging on a joint (an eye on the head) follows it. Any other mesh is placed by its node, whose scale
        // its vertices take.
        let id = index_of(node);
        let scale = nodes.rest_scale[id];
        let placement = Matrix {
            m00: scale,
            m11: scale,
            m22: scale,
            ..Matrix::default()
        };
        let rigid = make_rigid_vertex(
            if is_skinned {
                nodes.rest_world[id]
            } else {
                placement
            },
            joint.map_or(0, |joint| nodes.joint_of_node[index_of(joint)]),
        );
        let vertices = match skin {
            None => vec![rigid; mesh.num_vertices],
            Some(skin) => (0..mesh.num_vertices)
                .map(|vertex| place_skinned_vertex(nodes, skin, vertex, &rigid))
                .collect(),
        };
        Self {
            node,
            mesh,
            glb,
            morphs: list_morphs(mesh),
            vertices,
            is_skinned,
        }
    }

    fn write(mut self) {
        let mut primitives = Json::array();
        for part in &self.mesh.material_parts {
            if part.num_triangles > 0 {
                primitives.push(self.write_part(part));
            }
        }
        if primitives.is_empty() {
            return;
        }
        let mut out = json_object! { "name": &*self.node.element.name, "primitives": primitives };
        if !self.morphs.is_empty() {
            let weights: Vec<f32> = self
                .morphs
                .iter()
                .map(|morph| morph.channel.weight as f32)
                .collect();
            let names: Vec<&str> = self
                .morphs
                .iter()
                .map(|morph| morph.name.as_str())
                .collect();
            out.set("weights", weights);
            out.set("extras", json_object! { "targetNames": names });
        }
        let mesh_index = self.glb.append("meshes", out);
        let node = &mut self.glb.root["nodes"][index_of(self.node) - 1];
        node.set("mesh", mesh_index);
        if self.is_skinned {
            node.set("skin", 0);
        }
    }

    fn read_corner(&self, index: u32) -> Corner {
        let mesh = self.mesh;
        let vertex = mesh.vertex_indices[index as usize];
        let normal = mesh.vertex_normal[index as usize];
        let rest = transform_direction(&self.vertices[vertex as usize].normal_to_rest, normal);
        let mut out = Corner {
            normal: to_floats(vec3_normalize(rest)),
            vertex,
            ..Corner::default()
        };
        if let Some(uvs) = mesh.uv_sets.first() {
            out.uv0 = to_gltf_uv(uvs.vertex_uv[index as usize]);
        }
        if let Some(uvs) = mesh.uv_sets.get(1) {
            out.uv1 = to_gltf_uv(uvs.vertex_uv[index as usize]);
        }
        if mesh.vertex_color.exists {
            let color = mesh.vertex_color[index as usize];
            out.color = [
                color.x as f32,
                color.y as f32,
                color.z as f32,
                color.w as f32,
            ];
        }
        out
    }

    fn write_part(&mut self, part: &MeshPart) -> Json {
        let mut corners = Vec::with_capacity(part.num_triangles * 3);
        let mut face_corners = vec![0; self.mesh.max_face_triangles * 3];
        for &face in &part.face_indices {
            let face = self.mesh.faces[face as usize];
            let triangles = ufbx::triangulate_face(&mut face_corners, self.mesh, face);
            for triangle in face_corners[..triangles as usize * 3].as_chunks::<3>().0 {
                let mut triangle = triangle.map(|index| self.read_corner(index));
                // A mirrored part turns its corners around, so that its front stays its front.
                let to_rest = &self.vertices[triangle[0].vertex as usize].geometry_to_rest;
                if matrix_determinant(to_rest) < 0.0 {
                    triangle.swap(1, 2);
                }
                corners.extend(triangle);
            }
        }
        let indices = join_same_corners(&mut corners);

        let mut primitive = json_object! {
            "attributes": self.write_attributes(&corners),
            "indices": self.glb.add_indices(&indices),
        };
        if let Some(material) = self.node.materials.get(part.index as usize) {
            primitive.set("material", material.element.typed_id);
        }
        if !self.morphs.is_empty() {
            let mut targets = Json::array();
            for index in 0..self.morphs.len() {
                if let Some(shape) = &self.morphs[index].channel.target_shape {
                    targets.push(self.write_morph(shape, &corners));
                }
            }
            primitive.set("targets", targets);
        }
        primitive
    }

    fn add_per_corner<const WIDTH: usize>(
        &mut self,
        corners: &[Corner],
        shape: &str,
        read: impl Fn(&Self, &Corner) -> [f32; WIDTH],
    ) -> u32 {
        let values: Vec<f32> = corners
            .iter()
            .flat_map(|corner| read(self, corner))
            .collect();
        self.glb.add_floats(shape, corners.len(), &values)
    }

    fn write_attributes(&mut self, corners: &[Corner]) -> Json {
        let mut attributes = json_object! {
            "POSITION": self.add_per_corner(corners, "VEC3", |mesh, corner| {
                let vertex = corner.vertex as usize;
                to_floats(transform_position(&mesh.vertices[vertex].geometry_to_rest, mesh.mesh.vertices[vertex]))
            }),
            "NORMAL": self.add_per_corner(corners, "VEC3", |_, corner| corner.normal),
        };
        if !self.mesh.uv_sets.is_empty() {
            attributes.set(
                "TEXCOORD_0",
                self.add_per_corner(corners, "VEC2", |_, corner| corner.uv0),
            );
        }
        if self.mesh.uv_sets.len() > 1 {
            attributes.set(
                "TEXCOORD_1",
                self.add_per_corner(corners, "VEC2", |_, corner| corner.uv1),
            );
        }
        if self.mesh.vertex_color.exists {
            attributes.set(
                "COLOR_0",
                self.add_per_corner(corners, "VEC4", |_, corner| corner.color),
            );
        }
        if self.is_skinned {
            let joints: Vec<_> = corners
                .iter()
                .map(|corner| self.vertices[corner.vertex as usize].joints)
                .collect();
            attributes.set("JOINTS_0", self.glb.add_joints(&joints));
            let weights = self.add_per_corner(corners, "VEC4", |mesh, corner| {
                mesh.vertices[corner.vertex as usize].weights
            });
            attributes.set("WEIGHTS_0", weights);
        }
        attributes
    }

    fn write_morph(&mut self, shape: &BlendShape, corners: &[Corner]) -> Json {
        let offset_at = |offsets: &[Vec3], to_rest: &Matrix, corner: &Corner| {
            let index = get_blend_shape_offset_index(shape, corner.vertex as usize);
            if index == u32::MAX {
                return [0.0; 3];
            }
            let index = index as usize;
            let weight = shape.offset_weights.get(index).copied().unwrap_or(1.0);
            to_floats(scaled(transform_direction(to_rest, offsets[index]), weight))
        };
        let mut target = json_object! {
            "POSITION": self.add_per_corner(corners, "VEC3", |mesh, corner| {
                offset_at(&shape.position_offsets, &mesh.vertices[corner.vertex as usize].geometry_to_rest, corner)
            }),
        };
        if shape.num_offsets > 0 && shape.normal_offsets.len() == shape.num_offsets {
            let normals = self.add_per_corner(corners, "VEC3", |mesh, corner| {
                offset_at(
                    &shape.normal_offsets,
                    &mesh.vertices[corner.vertex as usize].normal_to_rest,
                    corner,
                )
            });
            target.set("NORMAL", normals);
        }
        target
    }
}

pub fn write_meshes(nodes: &FbxNodes, glb: &mut GlbWriter) {
    for node in &nodes.scene.nodes {
        if let Some(mesh) = &node.mesh
            && mesh.num_triangles > 0
        {
            MeshWriter::new(nodes, node, mesh, glb).write();
        }
    }
}
