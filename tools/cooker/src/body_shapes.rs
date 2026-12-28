//! Capsules for the trunk, the thighs, what hangs around them (skirts, coats), the forearms and the hands, measured
//! from the skinned vertices. A bone with too few points gets none.

use std::collections::HashSet;

use crate::capsule_fit::{Capsule, CapsuleNumbers, SurfacePoint, fit_capsule};
use crate::format::SkinnedVertex;
use crate::humanoid::{Avatar, BodyShape, BoneId};
use crate::mesh::RawVertex;
use plana_asset::skeleton::Skeleton;
use plana_asset::spring_bones::SpringBoneSet;
use plana_core::math::{Mat4, Vec3};

const MIN_POINTS: usize = 12;

/// A mesh vertex and the joint that moves it most.
#[derive(Clone, Copy, Debug)]
pub struct BodyPoint {
    pub position_m: Vec3,
    pub joint: u32,
    /// Its share of what is drawn of the triangles around it.
    pub area_m2: f32,
}

/// Leaves out the vertices around which nothing is drawn.
pub fn append_body_points(
    vertices: &[RawVertex],
    skin_vertices: &[SkinnedVertex],
    indices: &[u32],
    drawn_shares: &[f32],
    out_points: &mut Vec<BodyPoint>,
) {
    let mut added = Vec::with_capacity(vertices.len());
    for (vertex, skin) in vertices.iter().zip(skin_vertices) {
        let mut heaviest = 0;
        for index in 1..4 {
            if skin.weights[heaviest] < skin.weights[index] {
                heaviest = index;
            }
        }
        added.push(BodyPoint {
            position_m: Vec3::from(vertex.position),
            joint: u32::from(skin.joints[heaviest]),
            area_m2: 0.0,
        });
    }
    for (corners, drawn_share) in indices.chunks(3).zip(drawn_shares) {
        let corner_m = added[corners[0] as usize].position_m;
        let across = (added[corners[1] as usize].position_m - corner_m)
            .cross(added[corners[2] as usize].position_m - corner_m);
        let area_m2 = drawn_share * 0.5 * across.length();
        for &corner in corners {
            added[corner as usize].area_m2 += area_m2 / 3.0;
        }
    }
    out_points.extend(added.into_iter().filter(|point| point.area_m2 != 0.0));
}

struct OwnedPoint {
    surface: SurfacePoint,
    bone: BoneId,
    /// Swings on spring bones below the bone: a skirt, a coat tail.
    hangs: bool,
}

fn percentile(mut values: Vec<f32>, share: f32) -> f32 {
    let nth = ((values.len() - 1) as f32 * share) as usize;
    let (_, value, _) = values.select_nth_unstable_by(nth, f32::total_cmp);
    *value
}

fn is_trunk(bone: BoneId) -> bool {
    matches!(
        bone,
        BoneId::Hips | BoneId::Spine | BoneId::Chest | BoneId::UpperChest
    )
}

fn is_upper_leg(bone: BoneId) -> bool {
    matches!(bone, BoneId::LeftUpperLeg | BoneId::RightUpperLeg)
}

fn is_hand_part(bone: BoneId, left: bool) -> bool {
    if left {
        bone == BoneId::LeftHand
            || (BoneId::LeftThumbMetacarpal..=BoneId::LeftLittleDistal).contains(&bone)
    } else {
        bone == BoneId::RightHand
            || (BoneId::RightThumbMetacarpal..=BoneId::RightLittleDistal).contains(&bone)
    }
}

fn find_swinging_joints(skeleton: &Skeleton, spring_bones: &SpringBoneSet) -> Vec<bool> {
    let joints = spring_bones
        .springs
        .iter()
        .flat_map(|spring| &spring.joints);
    let names: HashSet<&str> = joints.map(|joint| joint.joint_name.as_str()).collect();
    let mut swings: Vec<bool> = Vec::with_capacity(skeleton.joints.len());
    for joint in &skeleton.joints {
        let parent_swings = joint.parent.is_some_and(|parent| swings[parent as usize]);
        swings.push(names.contains(joint.name.as_str()) || parent_swings);
    }
    swings
}

fn value_at(surface: &[SurfacePoint], value_of: impl Fn(Vec3) -> f32, share: f32) -> f32 {
    percentile(
        surface
            .iter()
            .map(|point| value_of(point.position_m))
            .collect(),
        share,
    )
}

fn median_distance_m(surface: &[SurfacePoint], start_m: Vec3, along: Vec3) -> f32 {
    let distance = |position_m: Vec3| {
        let from_start = position_m - start_m;
        (from_start - along * from_start.dot(along)).length()
    };
    value_at(surface, distance, 0.5)
}

/// A capsule from joint to joint that may leave the line between them sideways.
fn fit_limb(surface: &[SurfacePoint], start_m: Vec3, end_m: Vec3) -> Capsule {
    let along = (end_m - start_m).normalize();
    let across = along
        .cross(if along.z.abs() < 0.9 {
            Vec3::NEG_Z
        } else {
            Vec3::Y
        })
        .normalize();
    let other = along.cross(across);
    let radius_m = median_distance_m(surface, start_m, along);
    fit_capsule(
        surface,
        [radius_m, radius_m, 0.0, 0.0, 0.0, 0.0],
        6,
        |numbers| Capsule {
            start_m: start_m + across * numbers[2] + other * numbers[3],
            end_m: end_m + across * numbers[4] + other * numbers[5],
            start_radius_m: numbers[0],
            end_radius_m: numbers[1],
        },
    )
}

struct BodyMeasure<'a> {
    avatar: &'a Avatar,
    bind_model: Vec<Mat4>,
    points: Vec<OwnedPoint>,
    shapes: Vec<BodyShape>,
}

impl<'a> BodyMeasure<'a> {
    fn new(skeleton: &Skeleton, avatar: &'a Avatar, points: &[BodyPoint]) -> Self {
        let mut measure = Self {
            avatar,
            bind_model: skeleton.bind_model_matrices(),
            points: Vec::new(),
            shapes: Vec::new(),
        };
        let swings = find_swinging_joints(skeleton, &avatar.spring_bones);
        for point in points {
            let joint_index = point.joint as usize;
            let Some(joint) = skeleton.joints.get(joint_index) else {
                continue;
            };
            let to_model = measure.bind_model[joint_index] * joint.inverse_bind_matrix;
            let own_bone = avatar.bone_of_joint(point.joint);
            let mut bone = own_bone;
            let mut next = joint.parent;
            while let (None, Some(parent)) = (bone, next) {
                bone = avatar.bone_of_joint(parent);
                next = skeleton.joints[parent as usize].parent;
            }
            let Some(mut bone) = bone else { continue };
            let position_m = to_model.transform_point3(point.position_m);
            let hangs = swings[joint_index];
            if own_bone.is_none() && !hangs && bone == BoneId::Hips {
                bone = measure.find_leg_part(position_m);
            }
            let surface = SurfacePoint {
                position_m,
                area_m2: point.area_m2,
            };
            measure.points.push(OwnedPoint {
                surface,
                bone,
                hangs,
            });
        }
        measure
    }

    fn joint_m(&self, bone: BoneId) -> Option<Vec3> {
        let joint = self.avatar.joint_index(bone)?;
        Some(self.bind_model[joint as usize].w_axis.truncate())
    }

    /// MMD models skin the legs to helper joints that hang from the hips and copy the leg bones.
    fn find_leg_part(&self, position_m: Vec3) -> BoneId {
        for (upper, lower) in [
            (BoneId::LeftUpperLeg, BoneId::LeftLowerLeg),
            (BoneId::RightUpperLeg, BoneId::RightLowerLeg),
        ] {
            if let (Some(hip), Some(knee)) = (self.joint_m(upper), self.joint_m(lower))
                && (position_m.x > 0.0) == (hip.x > 0.0)
                && position_m.y < hip.y
            {
                return if position_m.y > knee.y { upper } else { lower };
            }
        }
        BoneId::Hips
    }

    /// Nothing when a part has too few points to measure.
    fn collect(&self, is_part: impl Fn(&OwnedPoint) -> bool) -> Option<Vec<SurfacePoint>> {
        let surface: Vec<_> = self
            .points
            .iter()
            .filter(|point| is_part(point))
            .map(|point| point.surface)
            .collect();
        (surface.len() >= MIN_POINTS).then_some(surface)
    }

    fn add(&mut self, bone: BoneId, capsule: &Capsule, flat_ends: bool) {
        let Some(joint) = self.avatar.joint_index(bone) else {
            return;
        };
        let to_joint = self.bind_model[joint as usize].inverse();
        self.shapes.push(BodyShape {
            bone,
            start_m: to_joint.transform_point3(capsule.start_m),
            end_m: to_joint.transform_point3(capsule.end_m),
            start_radius_m: capsule.start_radius_m.max(0.0),
            end_radius_m: capsule.end_radius_m.max(0.0),
            flat_ends,
        });
    }

    /// The trunk is wider than deep, so its capsules lie from side to side.
    fn measure_trunk(&mut self, bone: BoneId) -> Option<()> {
        let joint = self.joint_m(bone)?;
        let shoulder = self.joint_m(BoneId::LeftUpperArm)?;
        // Wings or a pack on the back reach farther from the spine than the body.
        let body_reach_m = shoulder.x.abs() * 2.0;
        let surface = self.collect(|point| {
            point.bone == bone
                && !point.hangs
                && (joint - point.surface.position_m).length() < body_reach_m
        })?;
        let height_m = value_at(&surface, |position_m| position_m.y, 0.5);
        let depth_m = value_at(&surface, |position_m| position_m.z, 0.5);
        let center_m = Vec3::new(0.0, height_m, depth_m);
        // Starts small, inside whatever stands off the body.
        let radius_m = value_at(
            &surface,
            |position_m| (position_m - center_m).length(),
            0.25,
        );
        let start = [radius_m * 0.5, height_m, depth_m, radius_m, 0.0, 0.0];
        let capsule = fit_capsule(&surface, start, 4, |numbers: &CapsuleNumbers| Capsule {
            start_m: Vec3::new(-numbers[0].abs(), numbers[1], numbers[2]),
            end_m: Vec3::new(numbers[0].abs(), numbers[1], numbers[2]),
            start_radius_m: numbers[3],
            end_radius_m: numbers[3],
        });
        self.add(bone, &capsule, false);
        Some(())
    }

    fn measure_thigh(&mut self, left: bool) -> Option<()> {
        let bone = if left {
            BoneId::LeftUpperLeg
        } else {
            BoneId::RightUpperLeg
        };
        let hip = self.joint_m(bone)?;
        let knee = self.joint_m(if left {
            BoneId::LeftLowerLeg
        } else {
            BoneId::RightLowerLeg
        })?;
        self.joint_m(BoneId::Hips)?;
        let thigh_surface = self.collect(|point| {
            point.bone == bone
                && !point.hangs
                && (point.surface.position_m.x > 0.0) == (hip.x > 0.0)
        })?;
        let thigh = fit_limb(&thigh_surface, hip, knee);
        self.add(bone, &thigh, false);

        // Only what hangs beside the leg: a tail or a bow behind the back is not in the way of a hand. A skirt has few
        // points, so both sides are measured together.
        let reach_m = f32::midpoint(thigh.start_radius_m, thigh.end_radius_m);
        let mut skirt = self.collect(|point| {
            let position_m = point.surface.position_m;
            point.hangs
                && (is_trunk(point.bone) || is_upper_leg(point.bone))
                && position_m.y < hip.y
                && position_m.y > knee.y
                && (position_m.z - hip.z).abs() < reach_m
        })?;
        for point in &mut skirt {
            point.position_m.x = point.position_m.x.copysign(hip.x);
        }
        let along = (knee - hip).normalize();
        let hem_m = value_at(&skirt, |position_m| (position_m - hip).dot(along), 0.95);
        let radius_m = median_distance_m(&skirt, hip, along);
        let cone = fit_capsule(
            &skirt,
            [radius_m, radius_m, 0.0, 0.0, 0.0, 0.0],
            2,
            |numbers| Capsule {
                start_m: hip,
                end_m: hip + along * hem_m,
                start_radius_m: numbers[0],
                end_radius_m: numbers[1],
            },
        );
        if cone.end_radius_m > thigh.start_radius_m {
            self.add(BoneId::Hips, &cone, true);
        }
        Some(())
    }

    fn measure_arm(&mut self, left: bool) -> Option<()> {
        let lower_arm = if left {
            BoneId::LeftLowerArm
        } else {
            BoneId::RightLowerArm
        };
        let hand = if left {
            BoneId::LeftHand
        } else {
            BoneId::RightHand
        };
        let elbow = self.joint_m(lower_arm)?;
        let wrist = self.joint_m(hand)?;
        if (wrist - elbow).length() < 1e-4 {
            return None;
        }
        if let Some(forearm) = self.collect(|point| point.bone == lower_arm) {
            self.add(lower_arm, &fit_limb(&forearm, elbow, wrist), false);
        }
        let hand_surface = self.collect(|point| is_hand_part(point.bone, left))?;
        let along = (wrist - elbow).normalize();
        let length_m = value_at(
            &hand_surface,
            |position_m| (position_m - wrist).dot(along),
            0.5,
        );
        let radius_m = median_distance_m(&hand_surface, wrist, along);
        let capsule = fit_capsule(
            &hand_surface,
            [length_m, radius_m, 0.0, 0.0, 0.0, 0.0],
            2,
            |numbers| Capsule {
                start_m: wrist,
                end_m: wrist + along * numbers[0].max(0.0),
                start_radius_m: numbers[1],
                end_radius_m: numbers[1],
            },
        );
        self.add(hand, &capsule, false);
        Some(())
    }
}

pub fn measure_body_shapes(
    skeleton: &Skeleton,
    avatar: &Avatar,
    points: &[BodyPoint],
) -> Vec<BodyShape> {
    let mut measure = BodyMeasure::new(skeleton, avatar, points);
    for bone in [
        BoneId::Hips,
        BoneId::Spine,
        BoneId::Chest,
        BoneId::UpperChest,
    ] {
        measure.measure_trunk(bone);
    }
    for left in [true, false] {
        measure.measure_thigh(left);
        measure.measure_arm(left);
    }
    measure.shapes
}
