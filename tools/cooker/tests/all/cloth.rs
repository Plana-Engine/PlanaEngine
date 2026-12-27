use std::collections::HashMap;
use std::f32::consts::TAU;

use plana_asset::cloth::Cloth;
use plana_asset::format::{SkinnedVertex, StaticVertex};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::spring_bones::{Spring, SpringJoint};
use plana_cooker::cloth::cook_cloth;
use plana_cooker::cloth_split::split_along_cloth;
use plana_cooker::mesh::{RawMesh, Submesh};
use plana_core::math::{Mat4, Vec3};

use crate::assert_near;

const ROWS: u32 = 7;
const TOP_M: f32 = 1.0;
const HEM_M: f32 = 0.4;
const RADIUS_M: f32 = 0.2;
const HIPS: u32 = 0;
const HEAD: u32 = 1;

/// A tube around the hips that strands of spring bones move, each its part of the way round. The top row is sewn to the
/// hips.
struct Skirt {
    skeleton: Skeleton,
    avatar: Avatar,
    mesh: RawMesh,
}

impl Skirt {
    fn new(strand_count: u32) -> Self {
        Self::hanging_from(HIPS, strand_count)
    }

    fn hanging_from(strand_parent: u32, strand_count: u32) -> Self {
        let mut skirt = Self {
            skeleton: Skeleton::default(),
            avatar: Avatar::default(),
            mesh: RawMesh::default(),
        };
        skirt.add_joint("Hips", None, Vec3::Y * TOP_M);
        skirt.add_joint("Head", Some(HIPS), Vec3::Y * 1.5);
        skirt.avatar.bones[BoneId::Hips as usize].joint_index = Some(HIPS);
        skirt.avatar.bones[BoneId::Head as usize].joint_index = Some(HEAD);
        for strand in 0..strand_count {
            let top_m = outward(strand, strand_count) * RADIUS_M + Vec3::Y * TOP_M;
            let joint = skirt.add_joint("Strand", Some(strand_parent), top_m);
            skirt.add_joint("StrandEnd", Some(joint), top_m - Vec3::Y * (TOP_M - HEM_M));
            skirt.avatar.spring_bones.springs.push(Spring {
                joints: vec![SpringJoint {
                    joint_index: Some(joint),
                    ..SpringJoint::default()
                }],
                ..Spring::default()
            });
        }
        skirt.add_tube(strand_count);
        skirt
    }

    fn add_joint(&mut self, name: &str, parent: Option<u32>, place_m: Vec3) -> u32 {
        self.skeleton.joints.push(Joint {
            name: name.to_owned(),
            parent,
            inverse_bind_matrix: Mat4::from_translation(-place_m),
            ..Joint::default()
        });
        self.skeleton.joints.len() as u32 - 1
    }

    fn add_tube(&mut self, strand_count: u32) {
        let columns = strand_count * 4;
        for row in 0..ROWS {
            let height_m = TOP_M + (HEM_M - TOP_M) * row as f32 / (ROWS - 1) as f32;
            for column in 0..columns {
                let out = outward(column, columns);
                self.mesh.vertices.push(StaticVertex {
                    position: (out * RADIUS_M + Vec3::Y * height_m).to_array(),
                    normal: out.to_array(),
                    ..StaticVertex::default()
                });
                let strand = ((column + 2) / 4) % strand_count;
                let joint = if row == 0 { HIPS } else { 2 + 2 * strand };
                self.mesh.skin_vertices.push(SkinnedVertex {
                    joints: [joint as u16, 0, 0, 0],
                    ..SkinnedVertex::default()
                });
                if row > 0 {
                    let next = (column + 1) % columns;
                    let (above, here) = ((row - 1) * columns, row * columns);
                    self.mesh.indices.extend([
                        above + column,
                        here + next,
                        here + column,
                        above + column,
                        above + next,
                        here + next,
                    ]);
                }
            }
        }
    }

    /// Another tube inside, as wide as this share of the skirt.
    fn add_inner_tube(
        &mut self,
        width: f32,
        change: impl Fn(&mut StaticVertex, &mut SkinnedVertex),
    ) {
        let count = self.mesh.vertices.len();
        for index in 0..count {
            let mut vertex = self.mesh.vertices[index];
            let mut skin = self.mesh.skin_vertices[index];
            vertex.position[0] *= width;
            vertex.position[2] *= width;
            change(&mut vertex, &mut skin);
            self.mesh.vertices.push(vertex);
            self.mesh.skin_vertices.push(skin);
        }
        let inner: Vec<u32> = self
            .mesh
            .indices
            .iter()
            .map(|corner| corner + count as u32)
            .collect();
        self.mesh.indices.extend(inner);
    }

    fn cook(&mut self) -> Cloth {
        cook_cloth(
            &self.skeleton,
            &self.avatar,
            std::slice::from_mut(&mut self.mesh),
        )
    }

    fn follows_cloth(&self, vertex: usize) -> bool {
        usize::from(self.mesh.skin_vertices[vertex].joints[0]) >= self.skeleton.joints.len()
    }
}

fn outward(index: u32, count: u32) -> Vec3 {
    let (sin, cos) = (TAU * index as f32 / count as f32).sin_cos();
    Vec3::new(cos, 0.0, sin)
}

#[test]
fn a_skirt_that_strands_move_all_around_becomes_cloth() {
    let mut skirt = Skirt::new(6);
    let on_bones = skirt.mesh.skin_vertices.clone();
    let cloth = skirt.cook();
    assert_eq!(cloth.vertices.len(), skirt.mesh.vertices.len());
    assert_eq!(cloth.triangles.len() * 3, skirt.mesh.indices.len());

    for (index, vertex) in skirt.mesh.vertices.iter().enumerate() {
        let skin = skirt.mesh.skin_vertices[index];
        if vertex.position[1] == TOP_M {
            assert_eq!(skin, on_bones[index]);
            continue;
        }
        let heaviest = (0..4)
            .max_by_key(|&influence| skin.weights[influence])
            .unwrap();
        assert!(skin.weights[heaviest] > 65000);
        let on_cloth = usize::from(skin.joints[heaviest]) - skirt.skeleton.joints.len();
        let on_cloth = cloth.vertices[on_cloth];
        assert_eq!(on_cloth.position_m, vertex.position);
        assert_near(on_cloth.hanging_length_m, TOP_M - vertex.position[1], 1e-4);
        assert_eq!(on_cloth.skin, on_bones[index]);
    }
}

#[test]
fn ribbons_and_hair_stay_on_their_bones() {
    for mut skirt in [Skirt::new(2), Skirt::hanging_from(HEAD, 6)] {
        let on_bones = skirt.mesh.skin_vertices.clone();
        assert!(skirt.cook().is_empty());
        assert_eq!(skirt.mesh.skin_vertices, on_bones);
    }
}

#[test]
fn a_lining_follows_the_cloth_outside_it() {
    let mut skirt = Skirt::new(6);
    let outer_count = skirt.mesh.vertices.len();
    skirt.add_inner_tube(0.95, |vertex, _| {
        vertex.normal = vertex.normal.map(|axis| -axis);
    });
    assert_eq!(skirt.cook().vertices.len(), outer_count);
    for (index, vertex) in skirt.mesh.vertices.iter().enumerate() {
        assert_eq!(skirt.follows_cloth(index), vertex.position[1] < TOP_M);
    }
}

#[test]
fn cloth_knows_the_clothes_under_it() {
    // The waist lies on the cloth, not under it, however the skirt's corners round.
    for strand_count in 4..=12 {
        assert!(
            Skirt::new(strand_count).cook().underlay.is_empty(),
            "{strand_count}"
        );
    }
    let mut covered = Skirt::new(6);
    let outer_count = covered.mesh.vertices.len();
    covered.add_inner_tube(0.9, |_, skin| skin.joints[0] = HIPS as u16);
    let cloth = covered.cook();
    assert!(cloth.underlay.len() > outer_count / 2);
    for under in &cloth.underlay {
        assert_near(under.gap_m, RADIUS_M * 0.1, 0.003);
        assert_eq!(u32::from(under.skin.joints[0]), HIPS);
    }
}

#[test]
fn triangles_on_the_cloth_are_split_flat_and_without_gaps() {
    fn area_m2(mesh: &RawMesh) -> f32 {
        let place = |corner: u32| Vec3::from(mesh.vertices[corner as usize].position);
        let triangles = mesh.indices.chunks(3).map(|corners| {
            let [a, b, c] = [0, 1, 2].map(|corner| place(corners[corner]));
            0.5 * (b - a).cross(c - a).length()
        });
        triangles.sum()
    }
    let mut skirt = Skirt::new(6);
    let cloth = skirt.cook();
    let mut mesh = skirt.mesh;
    mesh.submeshes.push(Submesh {
        index_count: mesh.indices.len() as u32,
        ..Submesh::default()
    });
    let (count_before, area_before_m2) = (mesh.vertices.len(), area_m2(&mesh));
    split_along_cloth(&cloth, skirt.skeleton.joints.len() as u32, &mut mesh);
    assert!(mesh.vertices.len() > 4 * count_before);
    assert_eq!(mesh.vertices.len(), mesh.skin_vertices.len());
    assert_eq!(mesh.submeshes[0].index_count as usize, mesh.indices.len());
    assert_near(area_m2(&mesh), area_before_m2, area_before_m2 * 1e-4);

    let mut triangles_on_side: HashMap<(u32, u32), u32> = HashMap::new();
    for corners in mesh.indices.chunks(3) {
        for side in 0..3 {
            let (from, to) = (corners[side], corners[(side + 1) % 3]);
            *triangles_on_side
                .entry((from.min(to), from.max(to)))
                .or_default() += 1;
        }
    }
    for ((from, _), count) in triangles_on_side {
        let height_m = mesh.vertices[from as usize].position[1];
        let is_rim = [TOP_M, HEM_M]
            .iter()
            .any(|rim_m| (height_m - rim_m).abs() < 1e-4);
        assert!(count == 2 || is_rim, "{count} triangles at {height_m} m");
    }
}
