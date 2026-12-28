//! Cooks the folds of a garment for the example poses into tiles of slopes, which the renderer mixes.

use std::collections::{BTreeSet, HashMap};

use plana_asset::cloth_folds::{
    ClothFoldsHeader, FOLD_ATLAS_TILES_PER_ROW, FOLD_MAP_TEXELS, FOLD_TILE_TEXELS,
    FOLD_TILES_PER_ROW, Fabric, FoldArmBones, FoldBones, FoldLegBones,
};
use plana_asset::fold_poses::{
    BodySide, FoldExample, FoldParts, FoldPose, fold_chains, fold_examples,
};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Quat, Vec2, Vec3, Vec4};
use plana_core::uuid::Uuid;
use rayon::prelude::*;

use crate::format::{self, AssetKind, Chunk, Cooked, PixelFormat, chunk};
use crate::texel_positions::visit_texels;
use crate::texture::{Size, encode_blocks};
use crate::wrinkle_mesh::{
    Folds, JointMove, WrinkleInput, WrinkleMesh, WrinkleSettings, smoothstep, split_shares,
};

const MAP_TEXELS: usize = FOLD_MAP_TEXELS as usize;
const TILE_TEXELS: usize = FOLD_TILE_TEXELS as usize;
const TILES_PER_ROW: usize = FOLD_TILES_PER_ROW as usize;
const LAYER_TEXELS: usize = MAP_TEXELS * MAP_TEXELS;
const LAYER_TILES: usize = TILES_PER_ROW * TILES_PER_ROW;

#[derive(Clone, Copy, Debug)]
pub struct ClothCorner {
    pub position_m: Vec3,
    pub normal: Vec3,
    pub tangent: Vec4,
    pub uv: Vec2,
    pub joints: [u16; 4],
    pub weights: [f32; 4],
}

/// The triangles of the meshes that have one material.
#[derive(Clone, Debug)]
pub struct Garment {
    pub fabric: Fabric,
    pub triangles: Vec<[ClothCorner; 3]>,
}

impl Garment {
    /// Adds what the mesh has of the material.
    pub fn append(&mut self, mesh: &Mesh, material: &str) {
        if mesh.skin_vertices.is_empty() {
            return;
        }
        let corner = |vertex: usize| {
            let (shape, skin) = (&mesh.vertices[vertex], &mesh.skin_vertices[vertex]);
            let sum: f32 = skin.weights.iter().copied().map(f32::from).sum();
            ClothCorner {
                position_m: Vec3::from(shape.position),
                normal: Vec3::from(shape.normal).normalize_or_zero(),
                tangent: Vec4::from(shape.tangent),
                uv: Vec2::from(shape.uv0),
                joints: skin.joints,
                weights: skin.weights.map(|weight| f32::from(weight) / sum.max(1.0)),
            }
        };
        for submesh in &mesh.submeshes {
            let path = mesh.material_paths.get(submesh.material_slot as usize);
            if path.is_none_or(|path| path != material) {
                continue;
            }
            let lod = submesh.lods[0];
            let first = lod.first_index as usize;
            let indices = &mesh.indices[first..first + lod.index_count as usize];
            let corners =
                indices.as_chunks::<3>().0.iter().map(|corners| {
                    corners.map(|index| corner((submesh.base_vertex + index) as usize))
                });
            self.triangles.extend(corners);
        }
    }
}

/// How strong the folds of a fabric are drawn, and how it bends.
struct FabricLook {
    settings: WrinkleSettings,
    slope: f32,
    crease: f32,
    /// The sine of the angle below which cloth stays plain; three times more, and the folds are whole.
    plain_below: f32,
}

/// A drawn garment has a few clear folds at the joints and plain cloth between them.
const FOLD_STRENGTH: f32 = 0.65;

fn look_of(fabric: Fabric) -> FabricLook {
    let cotton = WrinkleSettings {
        levels: 3,
        bending: 3e-9,
        slack: 1.0,
        pull: 0.01,
        highest_m: 0.03,
        farthest_slide_m: 0.03,
        steps: 500,
    };
    let (settings, slope, crease) = match fabric {
        Fabric::Cotton => (cotton, 1.0, 1.0),
        Fabric::Leather => (
            WrinkleSettings {
                bending: 1e-6,
                pull: 0.001,
                steps: 300,
                ..cotton
            },
            1.0,
            1.0,
        ),
        Fabric::Knit => (
            WrinkleSettings {
                bending: 1e-5,
                slack: 0.97,
                pull: 0.012,
                steps: 800,
                ..cotton
            },
            0.8,
            0.35,
        ),
        Fabric::Stocking => (
            WrinkleSettings {
                levels: 4,
                bending: 6e-11,
                slack: 0.86,
                highest_m: 0.003,
                farthest_slide_m: 0.006,
                steps: 400,
                ..cotton
            },
            1.0 / FOLD_STRENGTH,
            1.0 / FOLD_STRENGTH,
        ),
    };
    FabricLook {
        settings,
        slope: slope * FOLD_STRENGTH,
        crease: crease * FOLD_STRENGTH,
        plain_below: if fabric == Fabric::Stocking {
            0.03
        } else {
            0.08
        },
    }
}

/// The skeleton as the examples bend it.
struct FoldRig<'a> {
    skeleton: &'a Skeleton,
    places_m: Vec<Vec3>,
    bones: FoldBones,
    spine: u32,
    shoulders: [Option<u32>; 2],
}

impl<'a> FoldRig<'a> {
    fn new(skeleton: &'a Skeleton, avatar: &Avatar) -> Result<Self> {
        let find = |bone: BoneId| match avatar.joint_index(bone) {
            Some(joint) => Ok(joint),
            None => bail!("folds need the bone '{}'", bone.vrm_name()),
        };
        let places_m: Vec<Vec3> = skeleton
            .joints
            .iter()
            .map(|joint| joint.inverse_bind_matrix.inverse().w_axis.truncate())
            .collect();
        let direction = |from: u32, to: u32| {
            let way = places_m[to as usize] - places_m[from as usize];
            way.normalize_or(Vec3::NEG_Y).to_array()
        };
        let arm = |upper, lower, hand| -> Result<FoldArmBones> {
            let (upper, lower, hand) = (find(upper)?, find(lower)?, find(hand)?);
            Ok(FoldArmBones {
                upper,
                lower,
                upper_direction: direction(upper, lower),
                lower_direction: direction(lower, hand),
            })
        };
        let leg = |upper, lower| -> Result<FoldLegBones> {
            Ok(FoldLegBones {
                upper: find(upper)?,
                lower: find(lower)?,
            })
        };
        let spine = find(BoneId::Spine)?;
        let bones = FoldBones {
            hips: find(BoneId::Hips)?,
            chest: avatar.joint_index(BoneId::Chest).unwrap_or(spine),
            arms: [
                arm(BoneId::LeftUpperArm, BoneId::LeftLowerArm, BoneId::LeftHand)?,
                arm(
                    BoneId::RightUpperArm,
                    BoneId::RightLowerArm,
                    BoneId::RightHand,
                )?,
            ],
            legs: [
                leg(BoneId::LeftUpperLeg, BoneId::LeftLowerLeg)?,
                leg(BoneId::RightUpperLeg, BoneId::RightLowerLeg)?,
            ],
        };
        Ok(Self {
            shoulders: [BoneId::LeftShoulder, BoneId::RightShoulder]
                .map(|bone| avatar.joint_index(bone)),
            skeleton,
            places_m,
            bones,
            spine,
        })
    }

    /// The joint and all below it.
    fn mark_below(&self, roots: impl IntoIterator<Item = u32>) -> Vec<bool> {
        let mut is_below = vec![false; self.skeleton.joints.len()];
        for root in roots {
            is_below[root as usize] = true;
        }
        for (joint, record) in self.skeleton.joints.iter().enumerate() {
            is_below[joint] |= record
                .parent
                .is_some_and(|parent| is_below[parent as usize]);
        }
        is_below
    }

    /// How each joint moves the mesh in an example. The chest stands still.
    fn pose(&self, pose: FoldPose) -> Vec<JointMove> {
        let mut turns: HashMap<u32, Quat> = HashMap::new();
        for (index, side) in BodySide::BOTH.into_iter().enumerate() {
            let arm = &self.bones.arms[index];
            let straighten = |direction: [f32; 3]| {
                let direction = side.mirror_direction(Vec3::from(direction));
                plana_core::math::shortest_arc_rotation(direction, Vec3::X)
            };
            let from_right = straighten(arm.upper_direction).inverse();
            let upper = pose.upper_arm_turn() * from_right.inverse();
            let lower = from_right * pose.forearm_turn() * straighten(arm.lower_direction);
            // The shoulder blade takes a part of the way.
            let hanging = FoldPose::Rest.upper_arm_turn() * from_right.inverse();
            let raised = upper * hanging.inverse();
            let shoulder = match (self.shoulders[index], pose) {
                (None, _) => Quat::IDENTITY,
                (Some(_), FoldPose::UpperArm(_)) => {
                    Quat::IDENTITY.slerp(raised, 0.2) * Quat::IDENTITY.slerp(hanging, 0.15)
                }
                (Some(_), _) => Quat::IDENTITY.slerp(hanging, 0.15),
            };
            if let Some(joint) = self.shoulders[index] {
                turns.insert(joint, side.mirror(shoulder));
            }
            turns.insert(arm.upper, side.mirror(shoulder.inverse() * upper));
            turns.insert(arm.lower, side.mirror(lower));
            let leg = &self.bones.legs[index];
            turns.insert(leg.lower, pose.knee_turn());
        }
        let half_waist = Quat::from_scaled_axis(0.5 * pose.waist_turn());
        let still = JointMove {
            turn: Quat::IDENTITY,
            offset_m: Vec3::ZERO,
        };
        let about = |parent: &JointMove, joint: u32, turn: Quat| {
            let place = self.places_m[joint as usize];
            let turned = parent.turn * turn;
            JointMove {
                turn: turned,
                offset_m: parent.turn * place + parent.offset_m - turned * place,
            }
        };
        let above_chest = about(&still, self.bones.chest, half_waist);
        let above_spine = about(&above_chest, self.spine, half_waist);
        let mut moves: Vec<JointMove> = Vec::with_capacity(self.skeleton.joints.len());
        for (joint, record) in (0..).zip(&self.skeleton.joints) {
            let parent = record.parent.map(|parent| moves[parent as usize]);
            let own = if joint == self.bones.chest {
                still
            } else if joint == self.spine {
                above_chest
            } else {
                let parent = parent.unwrap_or(above_spine);
                turns
                    .get(&joint)
                    .map_or(parent, |&turn| about(&parent, joint, turn))
            };
            moves.push(own);
        }
        moves
    }
}

/// How much of the cloth at a point has folds of a kind.
#[derive(Clone, Copy, Debug, Default)]
struct Shares {
    arms_and_waist: f32,
    legs: f32,
}

/// The square of the texture that the map covers.
#[derive(Clone, Copy, Debug, PartialEq)]
struct MapSquare {
    first_uv: Vec2,
    uv_size: f32,
}

/// A point of the map that lies in a triangle of the finest mesh.
struct Sample {
    texel: usize,
    points: [usize; 3],
    shares: Vec3,
    tangent: Vec3,
    bitangent: Vec3,
}

struct FoldMap {
    layer_count: usize,
    samples: Vec<Sample>,
    sample_counts: Vec<f32>,
    /// Texels beside the cloth and where they get their folds from, as filtering reads past the edges.
    padding: Vec<(usize, usize)>,
}

type Texels = Vec<Vec4>;

/// The garment without its double points and faces, and which triangle each of its triangles was.
struct Cloth {
    input: WrinkleInput,
    sources: Vec<usize>,
}

fn join_cloth(triangles: &[[ClothCorner; 3]], shares: impl Fn(&ClothCorner) -> Shares) -> Cloth {
    const TOUCHES: f32 = 0.02;
    const PLACES_PER_M: f32 = 2e4;
    let mut input = WrinkleInput::default();
    let mut sources = Vec::new();
    let mut point_of_place = HashMap::new();
    let mut known_faces = BTreeSet::new();
    for (source, corners) in triangles.iter().enumerate() {
        let can_fold = corners
            .iter()
            .map(&shares)
            .any(|shares| shares.arms_and_waist.max(shares.legs) > TOUCHES);
        if !can_fold {
            continue;
        }
        let points = corners.each_ref().map(|corner| {
            let place = (corner.position_m * PLACES_PER_M).round().as_ivec3();
            *point_of_place.entry(place).or_insert_with(|| {
                input.positions_m.push(corner.position_m);
                input.normals.push(Vec3::ZERO);
                let joints = corner.joints.iter().map(|&joint| usize::from(joint));
                let weights = joints.zip(corner.weights);
                input
                    .weights
                    .push(weights.filter(|&(_, weight)| weight > 0.0).collect());
                input.positions_m.len() - 1
            })
        });
        let mut face = points;
        face.sort_unstable();
        let is_flat = face[0] == face[1] || face[1] == face[2];
        if is_flat || !known_faces.insert(face) {
            continue;
        }
        for (&point, corner) in points.iter().zip(corners) {
            input.normals[point] += corner.normal;
        }
        input.triangles.push(points);
        sources.push(source);
    }
    for normal in &mut input.normals {
        *normal = normal.normalize_or(Vec3::Y);
    }
    Cloth { input, sources }
}

impl MapSquare {
    /// Around the triangles of which a point has folds in any example.
    fn around_folds(
        garment: &Garment,
        cloth: &Cloth,
        finest: &WrinkleInput,
        folds: &[PointFolds],
    ) -> Self {
        const EMPTY_RIM: f32 = 2.0 / FOLD_MAP_TEXELS as f32;
        const SMALLEST: f32 = 0.02;
        let has_folds: Vec<bool> = (0..finest.positions_m.len())
            .into_par_iter()
            .map(|point| {
                folds
                    .iter()
                    .any(|folds| folds.slopes[point].length() > WEAKEST_SLOPE)
            })
            .collect();
        let finest_per_source = finest.triangles.len() / cloth.sources.len();
        let (mut low, mut high) = (Vec2::ONE, Vec2::ZERO);
        for (source, fine) in cloth
            .sources
            .iter()
            .zip(finest.triangles.chunks(finest_per_source))
        {
            if fine.as_flattened().iter().any(|&point| has_folds[point]) {
                let corners = &garment.triangles[*source];
                for corner in corners {
                    let uv = (corner.uv - corners[0].uv.floor()).clamp(Vec2::ZERO, Vec2::ONE);
                    (low, high) = (low.min(uv), high.max(uv));
                }
            }
        }
        let extent = (high - low).max_element().max(SMALLEST);
        let uv_size = (extent * (1.0 + 2.0 * EMPTY_RIM)).min(1.0);
        let first_uv = ((low + high - uv_size) * 0.5).clamp(Vec2::ZERO, Vec2::splat(1.0 - uv_size));
        Self { first_uv, uv_size }
    }
}

impl FoldMap {
    fn new(
        garment: &Garment,
        cloth: &Cloth,
        finest: &WrinkleInput,
        levels: usize,
        square: MapSquare,
    ) -> Self {
        /// Samples along a side of a texel.
        const FINENESS: usize = 2;
        const FINE_TEXELS: usize = MAP_TEXELS * FINENESS;
        let shares_of_fine = split_shares(levels);
        let mut samples = Vec::new();
        let mut halves = vec![[false; 2]; LAYER_TEXELS];
        for (source, fine) in cloth
            .sources
            .iter()
            .zip(finest.triangles.chunks(shares_of_fine.len()))
        {
            let corners = &garment.triangles[*source];
            let first_uv = corners[0].uv.floor();
            let sign = if corners[0].tangent.w < 0.0 {
                -1.0
            } else {
                1.0
            };
            let layer = usize::from(sign > 0.0);
            let mix = |shares: Vec3, value: &dyn Fn(&ClothCorner) -> Vec3| {
                value(&corners[0]) * shares.x
                    + value(&corners[1]) * shares.y
                    + value(&corners[2]) * shares.z
            };
            for (&points, shares) in fine.iter().zip(&shares_of_fine) {
                let uvs = shares.map(|shares| {
                    let uv = mix(shares, &|corner| (corner.uv - first_uv).extend(0.0)).truncate();
                    (uv - square.first_uv) / square.uv_size
                });
                let middle = shares.iter().sum::<Vec3>() / 3.0;
                let normal = mix(middle, &|corner| corner.normal).normalize_or(Vec3::Y);
                let along = mix(middle, &|corner| corner.tangent.truncate());
                let tangent = along
                    .reject_from_normalized(normal)
                    .normalize_or(normal.any_orthonormal_vector());
                visit_texels(uvs, FINE_TEXELS, |fine_texel, shares| {
                    let (x, y) = (
                        fine_texel % FINE_TEXELS / FINENESS,
                        fine_texel / FINE_TEXELS / FINENESS,
                    );
                    let texel = y * MAP_TEXELS + x;
                    halves[texel][layer] = true;
                    samples.push(Sample {
                        texel: layer * LAYER_TEXELS + texel,
                        points,
                        shares,
                        tangent,
                        bitangent: normal.cross(tangent) * sign,
                    });
                });
            }
        }
        let used = halves
            .iter()
            .filter(|halves| halves.contains(&true))
            .count();
        let shared = halves.iter().filter(|halves| **halves == [true; 2]).count();
        // Halves that only touch at a seam need no layers of their own.
        let layer_count = if shared * 20 > used { 2 } else { 1 };
        let mut sample_counts = vec![0.0; layer_count * LAYER_TEXELS];
        for sample in &mut samples {
            sample.texel %= sample_counts.len();
            sample_counts[sample.texel] += 1.0;
        }
        let padding = find_padding(&sample_counts);
        Self {
            layer_count,
            samples,
            sample_counts,
            padding,
        }
    }

    fn draw(&self, folds: &PointFolds) -> Texels {
        let PointFolds {
            slopes,
            depths,
            energies,
        } = folds;
        let mut texels = vec![Vec4::ZERO; self.sample_counts.len()];
        for sample in &self.samples {
            let [a, b, c] = sample.points;
            let mix =
                |values: &[f32]| Vec3::new(values[a], values[b], values[c]).dot(sample.shares);
            let slope = slopes[a] * sample.shares.x
                + slopes[b] * sample.shares.y
                + slopes[c] * sample.shares.z;
            texels[sample.texel] += Vec4::new(
                slope.dot(sample.tangent),
                slope.dot(sample.bitangent),
                mix(depths),
                mix(energies),
            );
        }
        for (texel, count) in texels.iter_mut().zip(&self.sample_counts) {
            *texel /= count.max(1.0);
        }
        for &(texel, source) in &self.padding {
            texels[texel] = texels[source];
        }
        texels
    }
}

fn find_padding(sample_counts: &[f32]) -> Vec<(usize, usize)> {
    const PASSES: usize = 2;
    let mut sources: Vec<Option<usize>> = (0..)
        .zip(sample_counts)
        .map(|(texel, &count)| (count > 0.0).then_some(texel))
        .collect();
    let mut padding = Vec::new();
    for _ in 0..PASSES {
        let before = sources.clone();
        for (texel, source) in sources.iter_mut().enumerate() {
            let (x, y) = (texel % MAP_TEXELS, texel % LAYER_TEXELS / MAP_TEXELS);
            if source.is_some() {
                continue;
            }
            let neighbors = [
                (x > 0).then(|| texel - 1),
                (x + 1 < MAP_TEXELS).then(|| texel + 1),
                (y > 0).then(|| texel - MAP_TEXELS),
                (y + 1 < MAP_TEXELS).then(|| texel + MAP_TEXELS),
            ];
            *source = neighbors.into_iter().flatten().find_map(|at| before[at]);
            if let Some(source) = *source {
                padding.push((texel, source));
            }
        }
    }
    padding
}

/// An example at each point of the cloth, as it is stored.
struct PointFolds {
    slopes: Vec<Vec3>,
    depths: Vec<f32>,
    /// How strong the folds around are.
    energies: Vec<f32>,
}

/// All that turns the solved folds of a garment into what is stored.
struct FoldArtist<'a> {
    mesh: &'a WrinkleMesh,
    look: FabricLook,
    shares: Vec<Shares>,
    poses: Vec<FoldPose>,
    /// Of each pose.
    folds: Vec<Folds>,
}

/// A pose without its weak folds.
struct DrawnFolds {
    slopes: Vec<Vec3>,
    depths: Vec<f32>,
}

impl FoldArtist<'_> {
    fn folds_of(&self, pose: FoldPose) -> Option<&Folds> {
        let index = self.poses.iter().position(|&known| known == pose)?;
        self.folds.get(index)
    }

    /// How the pose differs from the rest pose, and the rest pose from smooth cloth.
    fn draw_pose(&self, pose: FoldPose) -> DrawnFolds {
        /// So deep a fold is as dark as it gets.
        const DARKEST_DEPTH_M: f32 = 0.004;
        let Some(own) = self.folds_of(pose) else {
            return DrawnFolds {
                slopes: Vec::new(),
                depths: Vec::new(),
            };
        };
        let mut slopes = own.slopes.clone();
        let mut depths = own.depths_m.clone();
        if let Some(rest) = self
            .folds_of(FoldPose::Rest)
            .filter(|_| pose != FoldPose::Rest)
        {
            slopes
                .iter_mut()
                .zip(&rest.slopes)
                .for_each(|(own, rest)| *own -= rest);
            depths
                .iter_mut()
                .zip(&rest.depths_m)
                .for_each(|(own, rest)| *own -= rest);
        }
        let strengths = self.measure_energy(&slopes);
        for ((slope, depth), strength) in slopes.iter_mut().zip(&mut depths).zip(strengths) {
            let kept = smoothstep(self.look.plain_below, 4.0 * self.look.plain_below, strength);
            *slope *= kept * self.look.slope;
            *depth *= kept * self.look.crease / DARKEST_DEPTH_M;
        }
        DrawnFolds { slopes, depths }
    }

    /// The root of the mean square slope around each point.
    fn measure_energy(&self, slopes: &[Vec3]) -> Vec<f32> {
        let mut energies: Vec<f32> = slopes.iter().map(|slope| slope.length_squared()).collect();
        self.mesh.smooth(&mut energies);
        energies.into_iter().map(f32::sqrt).collect()
    }

    fn draw(&self, example: FoldExample) -> PointFolds {
        let DrawnFolds {
            mut slopes,
            mut depths,
        } = self.draw_pose(example.pose);
        if let FoldPose::WaistAside { lean, .. } = example.pose
            && lean != 0
        {
            // Leaning forward has an example of its own.
            let alone = self.draw_pose(FoldPose::Waist { lean, twist: 0 });
            slopes
                .iter_mut()
                .zip(alone.slopes)
                .for_each(|(own, alone)| *own -= alone);
            depths
                .iter_mut()
                .zip(alone.depths)
                .for_each(|(own, alone)| *own -= alone);
        }
        let points = self.mesh.finest().positions_m.iter().zip(&self.shares);
        for (index, (point, shares)) in points.enumerate() {
            let share = share_of(example, *point, *shares);
            slopes[index] *= share;
            depths[index] *= share;
        }
        let energies = self.measure_energy(&slopes);
        PointFolds {
            slopes,
            depths,
            energies,
        }
    }
}

/// How much of an example the cloth at a point shows.
fn share_of(example: FoldExample, point: Vec3, shares: Shares) -> f32 {
    /// Across the middle of the body one arm takes over from the other.
    const HALF_WIDTH_M: f32 = 0.03;
    let right = smoothstep(-HALF_WIDTH_M, HALF_WIDTH_M, point.x);
    let of_side = match example.side {
        None => 1.0,
        Some(BodySide::Left) => 1.0 - right,
        Some(BodySide::Right) => right,
    };
    let of_part = match example.pose {
        FoldPose::Rest => shares.arms_and_waist.max(shares.legs),
        FoldPose::Knee(_) => shares.legs,
        _ => shares.arms_and_waist,
    };
    of_side * of_part
}

/// Weaker folds nobody sees.
const WEAKEST_SLOPE: f32 = 0.05;

/// The tiles of all examples that have any folds.
#[derive(Default)]
struct TileStore {
    /// For each tile of the map: the example and the number of its tile here.
    entries: Vec<Vec<(usize, usize)>>,
    tiles: Vec<[[u8; 4]; TILE_TEXELS * TILE_TEXELS]>,
}

fn to_bytes(texel: Vec4) -> [u8; 4] {
    // The byte 128 stands for exactly 0, which a slope of nothing has to be.
    let signed = |value: f32| (128.0 + 127.0 * value.clamp(-1.0, 1.0)).round() as u8;
    let share = |value: f32| (255.0 * value.clamp(0.0, 1.0)).round() as u8;
    [
        signed(texel.x),
        signed(texel.y),
        signed(texel.z),
        share(texel.w),
    ]
}

impl TileStore {
    fn add(&mut self, example: usize, texels: &Texels) {
        for (tile, entries) in self.entries.iter_mut().enumerate() {
            let layer = tile / LAYER_TILES * LAYER_TEXELS;
            let (column, row) = (tile % TILES_PER_ROW, tile % LAYER_TILES / TILES_PER_ROW);
            let first = layer + (row * MAP_TEXELS + column) * TILE_TEXELS;
            let texel_at = |index: usize| {
                texels[first + index / TILE_TEXELS * MAP_TEXELS + index % TILE_TEXELS]
            };
            let has_folds = (0..TILE_TEXELS * TILE_TEXELS)
                .any(|index| texel_at(index).truncate().abs().max_element() > WEAKEST_SLOPE);
            if has_folds {
                entries.push((example, self.tiles.len()));
                self.tiles
                    .push(std::array::from_fn(|index| to_bytes(texel_at(index))));
            }
        }
    }

    /// The tiles side by side, in whole rows.
    fn encode_atlas(&self) -> (usize, Vec<u8>) {
        const ROW_TILES: usize = FOLD_ATLAS_TILES_PER_ROW as usize;
        const ROW_TEXELS: usize = ROW_TILES * TILE_TEXELS;
        let rows = self.tiles.len().div_ceil(ROW_TILES).max(1);
        let mut pixels = vec![to_bytes(Vec4::ZERO); rows * TILE_TEXELS * ROW_TEXELS];
        for (number, tile) in self.tiles.iter().enumerate() {
            let first = (number / ROW_TILES * ROW_TEXELS + number % ROW_TILES) * TILE_TEXELS;
            for (y, row) in tile.chunks(TILE_TEXELS).enumerate() {
                let start = first + y * ROW_TEXELS;
                pixels[start..start + TILE_TEXELS].copy_from_slice(row);
            }
        }
        let size = Size {
            width: ROW_TEXELS as u32,
            height: (rows * TILE_TEXELS) as u32,
        };
        let bytes = encode_blocks(pixels.as_flattened(), size, PixelFormat::Bc7Unorm);
        (rows * ROW_TILES, bytes)
    }
}

/// The joints that carry cloth with folds, and those that make up the limbs.
struct Carriers {
    arms_and_waist: Vec<bool>,
    legs: Vec<bool>,
    parts: FoldParts,
}

impl Carriers {
    /// What swings on spring bones hangs freely instead of folding.
    fn new(rig: &FoldRig<'_>, avatar: &Avatar, garment: &Garment) -> Self {
        let springs = avatar.spring_bones.springs.iter();
        let swinging = springs.flat_map(|spring| &spring.joints);
        let swings = rig.mark_below(swinging.filter_map(|joint| joint.joint_index));
        let bones = &rig.bones;
        let is_arm = rig.mark_below(bones.arms.map(|arm| arm.upper));
        let is_leg = rig.mark_below(bones.legs.map(|leg| leg.upper));
        let is_below_knee = rig.mark_below(bones.legs.map(|leg| leg.lower));
        let is_on_any = |is_part: &[bool]| {
            const CLEARLY: f32 = 0.5;
            garment.triangles.as_flattened().iter().any(|corner| {
                let joints = corner.joints.iter().zip(corner.weights);
                let on_part = joints.filter(|&(&joint, _)| {
                    is_part[usize::from(joint)] && !swings[usize::from(joint)]
                });
                on_part.map(|(_, weight)| weight).sum::<f32>() > CLEARLY
            })
        };
        let parts = FoldParts {
            arms_and_waist: garment.fabric != Fabric::Stocking && is_on_any(&is_arm),
            legs: is_on_any(&is_below_knee),
        };
        let joints = is_leg.iter().zip(&swings);
        Self {
            arms_and_waist: joints
                .clone()
                .map(|(is_leg, swings)| parts.arms_and_waist && !is_leg && !swings)
                .collect(),
            legs: joints
                .map(|(is_leg, swings)| parts.legs && *is_leg && !swings)
                .collect(),
            parts,
        }
    }

    fn shares(&self, weights: impl Iterator<Item = (usize, f32)>) -> Shares {
        let mut shares = Shares::default();
        for (joint, weight) in weights {
            shares.arms_and_waist += if self.arms_and_waist[joint] {
                weight
            } else {
                0.0
            };
            shares.legs += if self.legs[joint] { weight } else { 0.0 };
        }
        shares
    }
}

/// Fades the folds out toward cloth that swings, over a few centimeters, and at the waist, below which it hangs
/// from the hips.
fn fade_shares(mesh: &WrinkleMesh, carriers: &Carriers, rig: &FoldRig<'_>) -> Vec<Shares> {
    const NONE_AT: f32 = 0.5;
    let height_m = |joint: u32| rig.places_m[joint as usize].y;
    let none_below_m = height_m(rig.spine);
    let whole_above_m = none_below_m
        .midpoint(height_m(rig.bones.chest))
        .max(none_below_m + 0.03);
    let shares = mesh.finest().weights.iter();
    let shares: Vec<Shares> = shares
        .map(|weights| carriers.shares(weights.iter().copied()))
        .collect();
    let fade = |part: fn(&Shares) -> f32| {
        let mut values: Vec<f32> = shares.iter().map(part).collect();
        mesh.smooth(&mut values);
        values
            .into_iter()
            .map(|value| smoothstep(NONE_AT, 1.0, value))
            .collect::<Vec<_>>()
    };
    fade(|shares| shares.arms_and_waist)
        .into_iter()
        .zip(fade(|shares| shares.legs))
        .zip(&mesh.finest().positions_m)
        .map(|((arms_and_waist, legs), point)| Shares {
            arms_and_waist: arms_and_waist * smoothstep(none_below_m, whole_above_m, point.y),
            legs,
        })
        .collect()
}

pub fn cook_cloth_folds(
    garment: &Garment,
    skeleton: &Skeleton,
    avatar: &Avatar,
    source_hash: Uuid,
) -> Result<Cooked> {
    let rig = FoldRig::new(skeleton, avatar)?;
    let carriers = Carriers::new(&rig, avatar, garment);
    let parts = carriers.parts;
    if !parts.arms_and_waist && !parts.legs {
        bail!("no arm and no knee bends this material, so it needs no Fabric");
    }
    let look = look_of(garment.fabric);
    let levels = look.settings.levels;
    let cloth = join_cloth(&garment.triangles, |corner| {
        let joints = corner.joints.iter().map(|&joint| usize::from(joint));
        carriers.shares(joints.zip(corner.weights))
    });
    let mesh = WrinkleMesh::new(&cloth.input, &rig.pose(FoldPose::Rest), look.settings);
    let chains = fold_chains(parts);
    let folds = chains
        .par_iter()
        .flat_map_iter(|chain| {
            let poses: Vec<_> = chain.iter().map(|&pose| rig.pose(pose)).collect();
            mesh.solve_chain(&poses)
        })
        .collect::<Vec<_>>();
    let artist = FoldArtist {
        shares: fade_shares(&mesh, &carriers, &rig),
        mesh: &mesh,
        look,
        poses: chains.into_iter().flatten().collect(),
        folds,
    };
    let folds: Vec<PointFolds> = fold_examples(parts)
        .into_par_iter()
        .map(|example| artist.draw(example))
        .collect();
    let square = MapSquare::around_folds(garment, &cloth, mesh.finest(), &folds);
    let map = FoldMap::new(garment, &cloth, mesh.finest(), levels, square);
    let texels: Vec<Texels> = folds.par_iter().map(|folds| map.draw(folds)).collect();
    let mut store = TileStore {
        entries: vec![Vec::new(); map.layer_count * LAYER_TILES],
        tiles: Vec::new(),
    };
    for (example, texels) in texels.iter().enumerate() {
        store.add(example, texels);
    }
    pack(
        garment.fabric,
        parts,
        &rig.bones,
        square,
        &store,
        source_hash,
    )
}

fn pack(
    fabric: Fabric,
    parts: FoldParts,
    bones: &FoldBones,
    square: MapSquare,
    store: &TileStore,
    source_hash: Uuid,
) -> Result<Cooked> {
    let mut entries = Vec::new();
    let mut entry_starts = vec![0];
    for of_tile in &store.entries {
        for &(example, tile) in of_tile {
            entries.push((format::count_u32(example)? << 24) | format::count_u32(tile)?);
        }
        entry_starts.push(format::count_u32(entries.len())?);
    }
    let (tile_count, atlas) = store.encode_atlas();
    let header = ClothFoldsHeader {
        fabric,
        covers_arms_and_waist: parts.arms_and_waist.into(),
        covers_legs: parts.legs.into(),
        layer_count: format::count_u32(store.entries.len() / LAYER_TILES)?,
        tile_count: format::count_u32(tile_count)?,
        first_uv: square.first_uv.to_array(),
        uv_size: square.uv_size,
        bones: *bones,
    };
    let chunks = [
        Chunk::new(chunk::CLOTH_FOLDS_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(
            chunk::CLOTH_FOLDS_TILES,
            bytemuck::cast_slice(&entry_starts),
        ),
        Chunk::new(chunk::CLOTH_FOLDS_ENTRIES, bytemuck::cast_slice(&entries)),
        Chunk::new(chunk::CLOTH_FOLDS_ATLAS, &atlas),
    ];
    format::serialize_container(AssetKind::ClothFolds, source_hash, &chunks)
}
