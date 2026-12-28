use std::f32::consts::TAU;

use plana_asset::cloth_folds::{ClothFolds, Fabric};
use plana_asset::fold_poses::{BodySide, FoldPose};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::spring_bones::{Spring, SpringJoint};
use plana_cooker::cloth_folds::{ClothCorner, Garment, cook_cloth_folds};
use plana_core::error::Result;
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::uuid::Uuid;

use crate::assert_fails;

const SHOULDER_M: Vec3 = Vec3::new(0.15, 1.4, 0.0);
const ELBOW_M: Vec3 = Vec3::new(0.4, 1.4, 0.0);
const HAND_M: Vec3 = Vec3::new(0.65, 1.4, 0.0);

/// A body whose arms point to the sides.
struct Body {
    skeleton: Skeleton,
    avatar: Avatar,
}

impl Body {
    fn new() -> Self {
        let mut body = Self {
            skeleton: Skeleton::default(),
            avatar: Avatar::default(),
        };
        let hips = body.add(BoneId::Hips, None, Vec3::new(0.0, 1.0, 0.0));
        let spine = body.add(BoneId::Spine, Some(hips), Vec3::new(0.0, 1.1, 0.0));
        let mirrored = |place: Vec3| Vec3::new(-place.x, place.y, place.z);
        for (bones, place) in [
            (
                [
                    BoneId::LeftUpperArm,
                    BoneId::LeftLowerArm,
                    BoneId::LeftHand,
                    BoneId::LeftUpperLeg,
                    BoneId::LeftLowerLeg,
                ],
                &mirrored as &dyn Fn(Vec3) -> Vec3,
            ),
            (
                [
                    BoneId::RightUpperArm,
                    BoneId::RightLowerArm,
                    BoneId::RightHand,
                    BoneId::RightUpperLeg,
                    BoneId::RightLowerLeg,
                ],
                &|place| place,
            ),
        ] {
            let mut arm = spine;
            for (bone, at) in bones[..3].iter().zip([SHOULDER_M, ELBOW_M, HAND_M]) {
                arm = body.add(*bone, Some(arm), place(at));
            }
            let mut leg = hips;
            for (bone, height_m) in bones[3..].iter().zip([0.9, 0.5]) {
                leg = body.add(*bone, Some(leg), place(Vec3::new(0.1, height_m, 0.0)));
            }
        }
        body
    }

    fn add(&mut self, bone: BoneId, parent: Option<u32>, place_m: Vec3) -> u32 {
        self.skeleton.joints.push(Joint {
            name: bone.vrm_name().to_owned(),
            parent,
            inverse_bind_matrix: Mat4::from_translation(-place_m),
            ..Joint::default()
        });
        let joint = self.skeleton.joints.len() as u32 - 1;
        self.avatar.bones[bone as usize].joint_index = Some(joint);
        joint
    }

    /// A sleeve around the right arm, which its texture covers from the shoulder at the left to the hand at the right.
    fn sleeve(&self) -> Garment {
        const ALONG: usize = 8;
        const AROUND: usize = 6;
        const RADIUS_M: f32 = 0.05;
        let joint = |bone| self.avatar.joint_index(bone).unwrap() as u16;
        let (upper, lower) = (joint(BoneId::RightUpperArm), joint(BoneId::RightLowerArm));
        let corner = |along: usize, around: usize| {
            let uv = Vec2::new(along as f32 / ALONG as f32, around as f32 / AROUND as f32);
            let (sin, cos) = (uv.y * TAU).sin_cos();
            let normal = Vec3::new(0.0, cos, sin);
            let position_m = SHOULDER_M.lerp(HAND_M, uv.x) + normal * RADIUS_M;
            let on_lower = ((position_m.x - ELBOW_M.x) / 0.08 + 0.5).clamp(0.0, 1.0);
            ClothCorner {
                position_m,
                normal,
                tangent: Vec3::X.extend(1.0),
                uv,
                joints: [upper, lower, 0, 0],
                weights: [1.0 - on_lower, on_lower, 0.0, 0.0],
            }
        };
        let mut triangles = Vec::new();
        for along in 0..ALONG {
            for around in 0..AROUND {
                let [a, b, c, d] = [(0, 0), (1, 0), (0, 1), (1, 1)]
                    .map(|(right, down)| corner(along + right, around + down));
                triangles.extend([[a, c, b], [b, c, d]]);
            }
        }
        Garment {
            fabric: Fabric::Cotton,
            triangles,
        }
    }

    fn cook(&self, garment: &Garment) -> Result<ClothFolds> {
        let cooked =
            cook_cloth_folds(garment, &self.skeleton, &self.avatar, Uuid::from_seed(1, 0))?;
        ClothFolds::read("game://sleeve", &cooked.bytes)
    }
}

/// Where along the sleeve, in 32 parts, the map has tiles of the example.
fn columns_with_folds(folds: &ClothFolds, pose: FoldPose, side: BodySide) -> Vec<usize> {
    let example = folds
        .examples
        .iter()
        .position(|example| example.pose == pose && example.side == Some(side))
        .unwrap() as u32;
    let per_row = folds.header.tiles_per_row as usize;
    let tiles = folds.places.iter().enumerate();
    let with_folds = tiles.filter(|&(_, &place)| {
        let place = usize::from(place);
        place > 0
            && folds.entries
                [folds.entry_starts[place - 1] as usize..folds.entry_starts[place] as usize]
                .iter()
                .any(|entry| entry >> 24 == example)
    });
    with_folds
        .map(|(tile, _)| tile % per_row * 32 / per_row)
        .collect()
}

#[test]
fn a_sleeve_folds_around_the_elbow_that_bends() {
    let body = Body::new();
    let folds = body.cook(&body.sleeve()).unwrap();
    assert_eq!(folds.header.fabric, Fabric::Cotton);
    assert_eq!(folds.header.covers_legs, 0);
    assert_eq!(folds.header.layer_count, 1);
    let bent = FoldPose::Elbow {
        bend: 90,
        inward: 0,
        turn: 0,
    };
    let columns = columns_with_folds(&folds, bent, BodySide::Right);
    let near_elbow = columns.iter().filter(|column| (10..22).contains(*column));
    assert!(near_elbow.count() > 20, "{columns:?}");
    let far = columns.iter().filter(|column| !(6..26).contains(*column));
    assert!(far.count() * 10 < columns.len(), "{columns:?}");
    assert_eq!(columns_with_folds(&folds, bent, BodySide::Left).len(), 0);
}

#[test]
fn cloth_that_no_limb_bends_has_no_folds_to_cook() {
    let mut body = Body::new();
    let mut garment = body.sleeve();
    for corner in garment.triangles.as_flattened_mut() {
        corner.joints = [0; 4];
    }
    assert_fails(body.cook(&garment), "needs no Fabric");

    // A sleeve on a spring bone swings instead.
    let garment = body.sleeve();
    let arm = body.avatar.joint_index(BoneId::RightUpperArm);
    body.avatar.spring_bones.springs.push(Spring {
        joints: vec![SpringJoint {
            joint_index: arm,
            ..SpringJoint::default()
        }],
        ..Spring::default()
    });
    assert_fails(body.cook(&garment), "needs no Fabric");
}
