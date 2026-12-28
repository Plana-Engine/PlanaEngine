use std::f32::consts::PI;

use plana_asset::format::SkinnedVertex;
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::spring_bones::{Spring, SpringJoint};
use plana_cooker::body_shapes::{BodyPoint, append_body_points, measure_body_shapes};
use plana_cooker::mesh::RawVertex;
use plana_core::math::{Mat4, Vec3};

use crate::assert_near;

#[derive(Default)]
struct Body {
    skeleton: Skeleton,
    avatar: Avatar,
    points: Vec<BodyPoint>,
    joint_places_m: Vec<Vec3>,
}

impl Body {
    fn add_joint(&mut self, name: &str, parent: Option<u32>, place_m: Vec3) -> u32 {
        let parent_m = parent.map_or(Vec3::ZERO, |parent| self.joint_places_m[parent as usize]);
        self.joint_places_m.push(place_m);
        self.skeleton.joints.push(Joint {
            name: name.to_owned(),
            parent,
            bind_translation: place_m - parent_m,
            inverse_bind_matrix: Mat4::from_translation(-place_m),
            ..Joint::default()
        });
        self.skeleton.joints.len() as u32 - 1
    }

    fn add_bone(&mut self, bone: BoneId, parent: Option<u32>, place_m: Vec3) -> u32 {
        let joint = self.add_joint(bone.vrm_name(), parent, place_m);
        self.avatar.bones[bone as usize].joint_index = Some(joint);
        joint
    }

    /// Hips and a right leg; returns the joints of the hips and the thigh.
    fn with_leg() -> (Self, u32, u32) {
        let mut body = Self::default();
        let hips = body.add_bone(BoneId::Hips, None, Vec3::new(0.0, 1.0, 0.0));
        let thigh_m = Vec3::new(0.1, 0.9, 0.0);
        let thigh = body.add_bone(BoneId::RightUpperLeg, Some(hips), thigh_m);
        body.add_bone(BoneId::RightLowerLeg, Some(thigh), Vec3::new(0.1, 0.5, 0.0));
        (body, hips, thigh)
    }

    /// Rings of points around an upright line.
    fn add_tube(&mut self, joint: u32, top_m: Vec3, length_m: f32, radii_m: [f32; 2]) {
        for row in 0..=10 {
            let share = row as f32 / 10.0;
            let radius_m = radii_m[0] + (radii_m[1] - radii_m[0]) * share;
            for step in 0..24 {
                let (sin, cos) = (step as f32 * PI / 12.0).sin_cos();
                let offset_m = Vec3::new(cos * radius_m, -length_m * share, sin * radius_m);
                self.points.push(BodyPoint {
                    position_m: top_m + offset_m,
                    joint,
                    area_m2: 1e-3,
                });
            }
        }
    }
}

#[test]
fn the_thigh_and_the_skirt_around_it_are_measured_from_the_mesh() {
    let (mut body, hips, thigh) = Body::with_leg();
    body.add_tube(thigh, Vec3::new(0.1, 0.9, 0.0), 0.4, [0.07; 2]);
    let bare = measure_body_shapes(&body.skeleton, &body.avatar, &body.points);
    assert_eq!(bare.len(), 1);
    assert_eq!(bare[0].bone, BoneId::RightUpperLeg);
    assert_near(bare[0].start_radius_m, 0.07, 1e-4);
    assert_near(bare[0].start_m.y, 0.0, 1e-4);
    assert_near(bare[0].end_m.y, -0.4, 1e-4);

    let skirt = body.add_joint("Skirt", Some(hips), Vec3::new(0.0, 1.0, 0.0));
    body.add_tube(skirt, Vec3::new(0.0, 0.88, 0.0), 0.3, [0.2, 0.3]);
    body.avatar.spring_bones.springs.push(Spring {
        name: "Skirt".to_owned(),
        joints: vec![SpringJoint {
            joint_name: "Skirt".to_owned(),
            ..SpringJoint::default()
        }],
        ..Spring::default()
    });
    let dressed = measure_body_shapes(&body.skeleton, &body.avatar, &body.points);
    assert_eq!(dressed.len(), 2);
    let skirt = &dressed[1];
    assert_eq!(skirt.bone, BoneId::Hips);
    assert_near(skirt.start_radius_m, 0.10, 0.01);
    assert_near(skirt.end_radius_m, 0.19, 0.01);
    assert!(skirt.flat_ends);
    assert_near(skirt.end_m.y, -0.39, 1e-3);

    body.avatar.body_shapes.clone_from(&dressed);
    let text = body.avatar.to_json_text();
    let read = Avatar::from_json_text(text.as_bytes(), None).unwrap();
    assert_eq!(read.body_shapes.len(), 2);
    assert_eq!(read.body_shapes[1].bone, BoneId::Hips);
    assert_near(
        read.body_shapes[1].start_radius_m,
        skirt.start_radius_m,
        1e-5,
    );
    assert_near(read.body_shapes[1].end_radius_m, skirt.end_radius_m, 1e-5);
}

#[test]
fn a_thigh_that_is_skinned_to_a_helper_joint_under_the_hips_is_found() {
    let (mut body, hips, _) = Body::with_leg();
    let helper = body.add_joint("mmd_502", Some(hips), Vec3::new(0.1, 0.9, 0.0));
    body.add_tube(helper, Vec3::new(0.1, 0.89, 0.0), 0.7, [0.07; 2]);
    let shapes = measure_body_shapes(&body.skeleton, &body.avatar, &body.points);
    assert_eq!(shapes.len(), 1);
    assert_eq!(shapes[0].bone, BoneId::RightUpperLeg);
    assert_near(shapes[0].end_radius_m, 0.07, 1e-4);
}

#[test]
fn a_vertex_around_which_the_alpha_cutout_leaves_nothing_is_not_measured() {
    let corners = [[0.0, 0.0], [1.0, 0.0], [0.0, 1.0], [1.0, 1.0]];
    let vertices = corners.map(|[x, y]| RawVertex {
        position: [x, y, 0.0],
        ..RawVertex::default()
    });
    let skin = [SkinnedVertex::default(); 4];
    let mut points = Vec::new();
    append_body_points(
        &vertices,
        &skin,
        &[0, 1, 2, 1, 3, 2],
        &[0.6, 0.0],
        &mut points,
    );
    assert_eq!(points.len(), 3);
    assert_eq!(points[2].position_m.y, 1.0);
    assert_near(points[2].area_m2, 0.1, 1e-6);
}
