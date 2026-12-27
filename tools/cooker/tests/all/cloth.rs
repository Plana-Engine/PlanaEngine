use std::collections::BTreeMap;
use std::f32::consts::TAU;

use plana_asset::format::{SkinnedVertex, StaticVertex};
use plana_asset::humanoid::{Avatar, BoneId, BoneMapping};
use plana_asset::skeleton::{Cloth, Joint, Skeleton};
use plana_asset::spring_bones::{Spring, SpringJoint};
use plana_cooker::cloth::cook_cloth;
use plana_cooker::cloth_split::split_along_cloth;
use plana_cooker::mesh::{RawMesh, Submesh};
use plana_core::math::{Mat4, Vec3};

use crate::assert_near;

/// A tube around the hips from 1.0 m down to 0.4 m, moved by one spring bone strand per `strand_count`-th of its round.
/// Its top row is sewn to the hips.
#[derive(Default)]
struct Skirt {
    skeleton: Skeleton,
    avatar: Avatar,
    mesh: RawMesh,
}

const ROWS: u32 = 7;
const TOP_M: f32 = 1.0;
const HEM_M: f32 = 0.4;
const RADIUS_M: f32 = 0.2;

impl Skirt {
    fn new(strand_count: u32) -> Self {
        Self::hanging_from("Hips", strand_count)
    }

    fn hanging_from(strand_parent: &str, strand_count: u32) -> Self {
        let mut skirt = Self::default();
        skirt.add_bone(BoneId::Hips, None, Vec3::new(0.0, TOP_M, 0.0));
        skirt.add_bone(BoneId::Head, Some(0), Vec3::new(0.0, 1.5, 0.0));
        let parent = skirt.skeleton.find_joint(strand_parent);
        assert!(parent.is_some());
        let out = |index: u32, count: u32| {
            let angle = TAU * index as f32 / count as f32;
            Vec3::new(angle.cos(), 0.0, angle.sin())
        };
        for strand in 0..strand_count {
            let top = out(strand, strand_count) * RADIUS_M + Vec3::new(0.0, TOP_M, 0.0);
            let name = format!("Strand{strand}");
            let joint = skirt.add_joint(&name, parent, top);
            let end = top - Vec3::new(0.0, TOP_M - HEM_M, 0.0);
            skirt.add_joint(&format!("StrandEnd{strand}"), Some(joint), end);
            skirt.avatar.spring_bones.springs.push(Spring {
                joints: vec![SpringJoint {
                    joint_name: name,
                    joint_index: Some(joint),
                    ..SpringJoint::default()
                }],
                ..Spring::default()
            });
        }
        let columns = strand_count * 4;
        for row in 0..ROWS {
            let down = row as f32 / (ROWS - 1) as f32;
            let height_m = TOP_M * (1.0 - down) + HEM_M * down;
            for column in 0..columns {
                let out = out(column, columns);
                let place = out * RADIUS_M + Vec3::new(0.0, height_m, 0.0);
                skirt.mesh.vertices.push(StaticVertex {
                    position: place.to_array(),
                    normal: out.to_array(),
                    ..StaticVertex::default()
                });
                let joint = if row == 0 {
                    0
                } else {
                    2 + 2 * (((column + 2) / 4) % strand_count)
                };
                skirt.mesh.skin_vertices.push(SkinnedVertex {
                    joints: [joint as u16, 0, 0, 0],
                    ..SkinnedVertex::default()
                });
                if row > 0 {
                    let next = (column + 1) % columns;
                    let (above, here) = ((row - 1) * columns, row * columns);
                    let corners = [column, next].map(|column| [above + column, here + column]);
                    let [[a, b], [next_a, next_b]] = corners;
                    skirt.mesh.indices.extend([a, next_b, b, a, next_a, next_b]);
                }
            }
        }
        skirt
    }

    fn add_joint(&mut self, name: &str, parent: Option<u32>, model_m: Vec3) -> u32 {
        let joints = &mut self.skeleton.joints;
        let parent_m = parent.map_or(Vec3::ZERO, |parent| {
            -joints[parent as usize].inverse_bind_matrix.0[3].xyz()
        });
        joints.push(Joint {
            name: name.to_owned(),
            parent,
            bind_translation: model_m - parent_m,
            inverse_bind_matrix: Mat4::from_translation(-model_m),
            ..Joint::default()
        });
        joints.len() as u32 - 1
    }

    fn add_bone(&mut self, bone: BoneId, parent: Option<u32>, model_m: Vec3) {
        let name = format!("{bone:?}");
        let joint = self.add_joint(&name, parent, model_m);
        self.avatar.bones[bone as usize] = BoneMapping {
            joint_index: Some(joint),
            joint_name: name,
            ..BoneMapping::default()
        };
    }

    fn cook(&mut self) -> Cloth {
        cook_cloth(&self.skeleton, &self.avatar, &mut [&mut self.mesh])
    }

    fn joint_count(&self) -> usize {
        self.skeleton.joints.len()
    }

    /// Adds the vertices once more, `scale` times as far from the middle.
    fn copy_vertices(&mut self, scale: f32) {
        for vertex in self.mesh.vertices.clone() {
            let [x, y, z] = vertex.position;
            self.mesh.vertices.push(StaticVertex {
                position: [x * scale, y, z * scale],
                ..vertex
            });
        }
        let skin = self.mesh.skin_vertices.clone();
        self.mesh.skin_vertices.extend(skin);
    }
}

#[test]
fn a_skirt_that_spring_bone_strands_move_all_around_becomes_cloth() {
    let mut skirt = Skirt::new(6);
    let bone_skin = skirt.mesh.skin_vertices.clone();
    let cloth = skirt.cook();
    assert_eq!(cloth.vertices.len(), skirt.mesh.vertices.len());
    assert_eq!(cloth.indices.len(), skirt.mesh.indices.len());
    for (index, vertex) in skirt.mesh.vertices.iter().enumerate() {
        let skin = &skirt.mesh.skin_vertices[index];
        let height_m = vertex.position[1];
        if height_m == TOP_M {
            assert_eq!(skin.joints, bone_skin[index].joints);
            continue;
        }
        let heaviest = (0..4).max_by_key(|&slot| skin.weights[slot]).unwrap();
        assert!(skin.weights[heaviest] > 65000);
        let follows = usize::from(skin.joints[heaviest]) - skirt.joint_count();
        let particle = &cloth.vertices[follows];
        assert_eq!(particle.position_m, vertex.position);
        assert_near(particle.hanging_length_m, TOP_M - height_m, 1e-4);
        assert_eq!(particle.skin.joints, bone_skin[index].joints);
    }
}

#[test]
fn ribbons_and_hair_stay_with_the_spring_bones() {
    assert!(Skirt::new(2).cook().is_empty());
    let mut hair = Skirt::hanging_from("Head", 6);
    let bone_skin = hair.mesh.skin_vertices.clone();
    assert!(hair.cook().is_empty());
    assert_eq!(hair.mesh.skin_vertices, bone_skin);
}

#[test]
fn a_lining_follows_the_cloth_beside_it() {
    let mut skirt = Skirt::new(6);
    let outer_count = skirt.mesh.vertices.len();
    skirt.copy_vertices(0.95);
    for vertex in &mut skirt.mesh.vertices[outer_count..] {
        vertex.normal = vertex.normal.map(|axis| -axis);
    }
    for corners in skirt.mesh.indices.clone().as_chunks::<3>().0 {
        let inner = [corners[0], corners[2], corners[1]].map(|corner| corner + outer_count as u32);
        skirt.mesh.indices.extend(inner);
    }
    let cloth = skirt.cook();
    assert_eq!(cloth.vertices.len(), outer_count);
    for index in outer_count..skirt.mesh.vertices.len() {
        if skirt.mesh.vertices[index].position[1] < TOP_M {
            let joint = skirt.mesh.skin_vertices[index].joints[0];
            assert!(usize::from(joint) >= skirt.joint_count());
        }
    }
}

#[test]
fn cloth_knows_the_clothes_under_it() {
    // The waist lies on the cloth, not under it, however the skirt's corners round.
    for strand_count in 4..=12 {
        assert_eq!(
            Skirt::new(strand_count).cook().underlay,
            [] as [plana_asset::format::ClothUnderlay; 0]
        );
    }

    let mut covered = Skirt::new(6);
    let outer_count = covered.mesh.vertices.len();
    covered.copy_vertices(0.9);
    covered.mesh.skin_vertices[outer_count..].fill(SkinnedVertex::default());
    let inner: Vec<u32> = covered
        .mesh
        .indices
        .iter()
        .map(|corner| corner + outer_count as u32)
        .collect();
    covered.mesh.indices.extend(inner);
    let cloth = covered.cook();
    assert!(cloth.underlay.len() > outer_count / 2);
    for under in &cloth.underlay {
        assert_near(under.gap_m, RADIUS_M * 0.1, 0.003);
        assert_eq!(under.skin.joints[0], 0);
    }
}

fn area_m2(mesh: &RawMesh) -> f32 {
    let areas = mesh.indices.as_chunks::<3>().0.iter().map(|corners| {
        let at = |corner: usize| Vec3::from(mesh.vertices[corners[corner] as usize].position);
        0.5 * (at(1) - at(0)).cross(at(2) - at(0)).length()
    });
    areas.sum()
}

#[test]
fn triangles_on_the_cloth_are_split_flat_and_without_gaps() {
    let mut skirt = Skirt::new(6);
    let cloth = skirt.cook();
    let first_cloth_joint = skirt.joint_count() as u32;
    let mut mesh = skirt.mesh;
    mesh.submeshes = vec![Submesh {
        index_count: mesh.indices.len() as u32,
        ..Submesh::default()
    }];
    let (vertices_before, area_before_m2) = (mesh.vertices.len(), area_m2(&mesh));
    split_along_cloth(&cloth, first_cloth_joint, &mut mesh);
    assert!(mesh.vertices.len() > 4 * vertices_before);
    assert_near(area_m2(&mesh), area_before_m2, 1e-4 * area_before_m2);
    assert_eq!(mesh.submeshes[0].index_count as usize, mesh.indices.len());

    let mut triangles_on_side = BTreeMap::<(u32, u32), u32>::new();
    for corners in mesh.indices.as_chunks::<3>().0 {
        for (from, to) in [(0, 1), (1, 2), (2, 0)] {
            let (from, to) = (corners[from], corners[to]);
            *triangles_on_side
                .entry((from.min(to), from.max(to)))
                .or_default() += 1;
        }
    }
    for ((vertex, _), count) in triangles_on_side {
        let height_m = mesh.vertices[vertex as usize].position[1];
        let is_rim = height_m == TOP_M || (height_m - HEM_M).abs() < 1e-5;
        assert!(count == 2 || is_rim, "a gap at {height_m} m");
    }
}
