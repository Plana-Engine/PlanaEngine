//! Finds the cloth that hangs around the body of a character, such as a skirt or a coat, and hangs its meshes on it.

use std::cmp::Reverse;
use std::collections::{BTreeMap, BTreeSet, BinaryHeap, HashMap, HashSet};

use rayon::prelude::*;

use plana_asset::cloth::{Cloth, cross_triangle};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Vec3, safe_normalize};

use crate::format::{ClothVertex, SkinnedVertex, UnderlayPoint};
use crate::mesh::RawMesh;

const MIN_STRANDS: usize = 3;
/// A point with less of its weight on the strands is sewn on.
const SEWN_SHARE: f32 = 0.15;
const TOUCHED_SHARE: f32 = 0.02;
const STRAND_SHARE: f32 = 0.3;
const LINING_DISTANCE_M: f32 = 0.03;
const TRIM_DISTANCE_M: f32 = 0.06;
/// Thin steps, such as the thickness of a hem or of a pocket, are one place of the cloth.
const STEP_M: f32 = 0.02;
/// The waist, sewn to the cloth, lies on it instead of under it. Rounding alone must not decide that.
const TOUCHING_M: f32 = 0.0005;
const UNDERLAY_DEPTH_M: f32 = 0.08;
const UNDERLAY_SPACING_M: f32 = 0.025;

/// Where the vertices of the meshes meet.
struct Point {
    position_m: Vec3,
    normal: Vec3,
    skin: SkinnedVertex,
    hanging_share: f32,
    main_strand: Option<usize>,
}

#[derive(Default)]
struct Surface {
    points: Vec<Point>,
    triangles: Vec<[usize; 3]>,
    /// For each mesh and vertex.
    point_of_vertex: Vec<Vec<usize>>,
}

/// Three or more spring bone strands must move the cloth, all around or beside each other. The vertices on it, and on
/// the pockets, linings and trims beside it, then follow the cloth instead of the bones. Empty when the model has none.
pub fn cook_cloth(skeleton: &Skeleton, avatar: &Avatar, meshes: &mut [RawMesh]) -> Cloth {
    let strand_of_joint = list_strands(skeleton, avatar);
    let strand_count = strand_of_joint
        .iter()
        .flatten()
        .max()
        .map_or(0, |last| last + 1);
    let Some(hips) = avatar.joint_index(BoneId::Hips) else {
        return Cloth::default();
    };
    if strand_count < MIN_STRANDS {
        return Cloth::default();
    }
    let surface = Surface::join(meshes, &strand_of_joint);
    let piece_of_point = surface.find_pieces();
    let cloth_pieces = surface.find_cloth_pieces(&piece_of_point);
    if cloth_pieces.is_empty() {
        return Cloth::default();
    }
    let is_on_cloth: Vec<bool> = (piece_of_point.iter())
        .map(|piece| cloth_pieces.contains(piece))
        .collect();
    let mut cloth = surface.build_cloth(&is_on_cloth, joint_place(skeleton, hips));

    let first_joint = skeleton.joints.len() as u32;
    let skin_of_point: Vec<Option<SkinnedVertex>> = surface
        .points
        .par_iter()
        .zip(&is_on_cloth)
        .map(|(point, &is_on_cloth)| {
            if point.hanging_share <= TOUCHED_SHARE {
                return None;
            }
            let (distance_m, skin) = bind_to_cloth(&cloth, point.position_m, first_joint)?;
            (is_on_cloth || distance_m < TRIM_DISTANCE_M).then_some(skin)
        })
        .collect();
    cloth.underlay = surface.find_underlay(&skin_of_point, &cloth);
    let skinned = meshes.iter_mut().zip(&surface.point_of_vertex);
    for (mesh, points) in skinned {
        for (skin, &point) in mesh.skin_vertices.iter_mut().zip(points) {
            if let Some(on_cloth) = skin_of_point[point] {
                *skin = on_cloth;
            }
        }
    }
    cloth
}

fn joint_place(skeleton: &Skeleton, joint: u32) -> Vec3 {
    let bind = skeleton.joints[joint as usize]
        .inverse_bind_matrix
        .inverse();
    bind.w_axis.truncate()
}

/// A strand that points away from the body, such as a hood or a sleeve, does not hang.
fn hangs_down(skeleton: &Skeleton, first: u32, last: u32) -> bool {
    let child = skeleton
        .joints
        .iter()
        .position(|joint| joint.parent == Some(last));
    let end = child.map_or(last, |child| child as u32);
    let along = joint_place(skeleton, end) - joint_place(skeleton, first);
    along.y < -0.6 * along.length()
}

/// The strand of each joint. Hair and sleeves are left to the spring bones.
fn list_strands(skeleton: &Skeleton, avatar: &Avatar) -> Vec<Option<usize>> {
    let bones = [
        BoneId::Neck,
        BoneId::Head,
        BoneId::LeftUpperArm,
        BoneId::RightUpperArm,
    ];
    let not_cloth: Vec<u32> = bones
        .into_iter()
        .filter_map(|bone| avatar.joint_index(bone))
        .collect();
    let is_hair_or_sleeve = |joint: u32| {
        let mut upward =
            std::iter::successors(Some(joint), |&joint| skeleton.joints[joint as usize].parent);
        upward.any(|joint| not_cloth.contains(&joint))
    };
    let mut strand_of_joint = vec![None; skeleton.joints.len()];
    let mut strand = 0;
    for spring in &avatar.spring_bones.springs {
        let joints: Vec<u32> = spring
            .joints
            .iter()
            .filter_map(|joint| joint.joint_index)
            .collect();
        let (Some(&first), Some(&last)) = (joints.first(), joints.last()) else {
            continue;
        };
        if is_hair_or_sleeve(first) || !hangs_down(skeleton, first, last) {
            continue;
        }
        for joint in joints {
            strand_of_joint[joint as usize] = Some(strand);
        }
        strand += 1;
    }
    strand_of_joint
}

impl Point {
    fn new(position_m: Vec3, skin: SkinnedVertex, strand_of_joint: &[Option<usize>]) -> Self {
        let mut share_of_strand: BTreeMap<usize, f32> = BTreeMap::new();
        for (&joint, weight) in skin.joints.iter().zip(skin.weights) {
            if let Some(&Some(strand)) = strand_of_joint.get(usize::from(joint)) {
                *share_of_strand.entry(strand).or_default() += f32::from(weight) / 65535.0;
            }
        }
        let heaviest = share_of_strand.iter().max_by(|a, b| a.1.total_cmp(b.1));
        Self {
            position_m,
            normal: Vec3::ZERO,
            skin,
            hanging_share: share_of_strand.values().sum(),
            main_strand: heaviest
                .filter(|&(_, &share)| share > STRAND_SHARE)
                .map(|(&strand, _)| strand),
        }
    }
}

impl Surface {
    fn join(meshes: &[RawMesh], strand_of_joint: &[Option<usize>]) -> Self {
        let mut joined = Self::default();
        let mut point_at: HashMap<[i32; 3], usize> = HashMap::new();
        for mesh in meshes {
            let mut points = Vec::with_capacity(mesh.skin_vertices.len());
            for (vertex, &skin) in mesh.vertices.iter().zip(&mesh.skin_vertices) {
                let place = vertex.position.map(|meters| (meters * 1e5).round() as i32);
                let point = *point_at.entry(place).or_insert_with(|| {
                    let position_m = vertex.position.into();
                    joined
                        .points
                        .push(Point::new(position_m, skin, strand_of_joint));
                    joined.points.len() - 1
                });
                joined.points[point].normal += Vec3::from(vertex.normal);
                points.push(point);
            }
            if !points.is_empty() {
                let triangles = mesh.indices.as_chunks::<3>().0.iter();
                let triangles =
                    triangles.map(|corners| corners.map(|corner| points[corner as usize]));
                joined
                    .triangles
                    .extend(triangles.filter(|[a, b, c]| a != b && b != c && a != c));
            }
            joined.point_of_vertex.push(points);
        }
        for point in &mut joined.points {
            point.normal = safe_normalize(point.normal, Vec3::Y);
        }
        joined
    }

    /// The connected piece that each point belongs to, named by one of its points.
    fn find_pieces(&self) -> Vec<usize> {
        fn root(parents: &mut [usize], mut at: usize) -> usize {
            while parents[at] != at {
                parents[at] = parents[parents[at]];
                at = parents[at];
            }
            at
        }
        let mut parents: Vec<usize> = (0..self.points.len()).collect();
        for &[a, b, c] in &self.triangles {
            for other in [b, c] {
                let (into, from) = (root(&mut parents, a), root(&mut parents, other));
                parents[from] = into;
            }
        }
        (0..parents.len())
            .map(|at| root(&mut parents, at))
            .collect()
    }

    fn find_cloth_pieces(&self, piece_of_point: &[usize]) -> HashSet<usize> {
        let mut strands_on_piece: HashMap<usize, BTreeSet<usize>> = HashMap::new();
        for (point, &piece) in self.points.iter().zip(piece_of_point) {
            if let Some(strand) = point.main_strand {
                strands_on_piece.entry(piece).or_default().insert(strand);
            }
        }
        let has_enough = |(_, strands): &(usize, BTreeSet<usize>)| strands.len() >= MIN_STRANDS;
        let found = strands_on_piece.into_iter().filter(has_enough);
        found.map(|(piece, _)| piece).collect()
    }

    /// Of two layers back to back, the one that faces the middle of the body only follows the other.
    fn find_lining(&self, hanging: &[usize], middle_m: Vec3) -> HashSet<usize> {
        let is_lining = |&&at: &&usize| {
            let inside = &self.points[at];
            let mut from_middle = inside.position_m - middle_m;
            from_middle.y = 0.0;
            inside.normal.dot(from_middle) < 0.0
                && hanging.iter().any(|&other| {
                    let outside = &self.points[other];
                    outside.position_m.distance(inside.position_m) < LINING_DISTANCE_M
                        && outside.normal.dot(inside.normal) < -0.4
                })
        };
        hanging.par_iter().filter(is_lining).copied().collect()
    }

    /// For each point the one that stands for it.
    fn merge_steps(&self, triangles: &[[usize; 3]]) -> Vec<usize> {
        let mut steps = Vec::new();
        for &[a, b, c] in triangles {
            for (one, other) in [(a, b), (b, c), (c, a)] {
                let length_m = self.points[one]
                    .position_m
                    .distance(self.points[other].position_m);
                if length_m < STEP_M {
                    steps.push((length_m, one.min(other), one.max(other)));
                }
            }
        }
        steps.sort_by(|a, b| a.0.total_cmp(&b.0).then((a.1, a.2).cmp(&(b.1, b.2))));
        let mut stands_for: Vec<usize> = (0..self.points.len()).collect();
        let mut has_others = vec![false; self.points.len()];
        for (_, first, second) in steps {
            let keeps_first = self.points[first].hanging_share <= self.points[second].hanging_share;
            let (kept, dropped) = if keeps_first {
                (first, second)
            } else {
                (second, first)
            };
            if stands_for[kept] == kept && stands_for[dropped] == dropped && !has_others[dropped] {
                stands_for[dropped] = kept;
                has_others[kept] = true;
            }
        }
        stands_for
    }

    fn build_cloth(&self, is_on_cloth: &[bool], middle_m: Vec3) -> Cloth {
        let hangs = |point: usize| self.points[point].hanging_share > TOUCHED_SHARE;
        let hanging: Vec<usize> = (0..self.points.len())
            .filter(|&point| is_on_cloth[point] && hangs(point))
            .collect();
        let lining = self.find_lining(&hanging, middle_m);
        let is_cloth = |corners: &&[usize; 3]| {
            is_on_cloth[corners[0]]
                && corners.iter().any(|&corner| hangs(corner))
                && !corners.iter().any(|corner| lining.contains(corner))
        };
        let triangles: Vec<[usize; 3]> = self.triangles.iter().filter(is_cloth).copied().collect();
        let stands_for = self.merge_steps(&triangles);

        let mut cloth = Cloth::default();
        let mut is_sewn = Vec::new();
        let mut added = HashSet::new();
        let mut vertex_of_point: HashMap<usize, u32> = HashMap::new();
        for corners in triangles {
            let corners = corners.map(|corner| stands_for[corner]);
            let mut sorted = corners;
            sorted.sort_unstable();
            if sorted[0] == sorted[1] || sorted[1] == sorted[2] || !added.insert(sorted) {
                continue;
            }
            cloth.triangles.push(corners.map(|corner| {
                *vertex_of_point.entry(corner).or_insert_with(|| {
                    let point = &self.points[corner];
                    is_sewn.push(point.hanging_share < SEWN_SHARE);
                    cloth.vertices.push(ClothVertex {
                        position_m: point.position_m.to_array(),
                        hanging_length_m: 0.0,
                        skin: point.skin,
                    });
                    cloth.vertices.len() as u32 - 1
                })
            }));
        }
        measure_hanging_lengths(&mut cloth, &is_sewn);
        cloth
    }

    /// Points a little inside the cloth whose surface faces it, one for each cell of a grid.
    fn find_underlay(
        &self,
        skin_of_point: &[Option<SkinnedVertex>],
        cloth: &Cloth,
    ) -> Vec<UnderlayPoint> {
        let gap_m = |point: &Point| {
            let gaps_m = cloth.triangles.iter().filter_map(|triangle| {
                let corners =
                    triangle.map(|corner| cloth.vertices[corner as usize].position_m.into());
                let (along_m, _) = cross_triangle(point.position_m, point.normal, corners)?;
                (along_m > TOUCHING_M).then_some(along_m)
            });
            gaps_m.fold(UNDERLAY_DEPTH_M, f32::min)
        };
        let under: Vec<(f32, &Point)> = self
            .points
            .par_iter()
            .zip(skin_of_point)
            .filter(|(_, skin)| skin.is_none())
            .map(|(point, _)| (gap_m(point), point))
            .filter(|&(gap_m, _)| gap_m < UNDERLAY_DEPTH_M)
            .collect();
        let mut nearest_in_cell: BTreeMap<[i32; 3], (f32, &Point)> = BTreeMap::new();
        for (gap_m, point) in under {
            let cell = (point.position_m / UNDERLAY_SPACING_M).floor().as_ivec3();
            let nearest = nearest_in_cell
                .entry(cell.to_array())
                .or_insert((gap_m, point));
            if gap_m < nearest.0 {
                *nearest = (gap_m, point);
            }
        }
        let nearest = nearest_in_cell.into_values();
        nearest
            .map(|(gap_m, point)| UnderlayPoint {
                position_m: point.position_m.to_array(),
                gap_m,
                normal: point.normal.to_array(),
                padding0: 0.0,
                skin: point.skin,
            })
            .collect()
    }
}

/// The shortest way along the cloth to a sewn vertex. A part that nothing holds stays with the bones.
fn measure_hanging_lengths(cloth: &mut Cloth, is_sewn: &[bool]) {
    /// Orders the heap; the lengths are finite and never negative, so their bits are in the same order.
    fn order(length_m: f32, vertex: u32) -> Reverse<(u32, u32)> {
        Reverse((length_m.to_bits(), vertex))
    }
    let place = |vertex: u32| Vec3::from(cloth.vertices[vertex as usize].position_m);
    let mut neighbors = vec![Vec::new(); cloth.vertices.len()];
    for &[a, b, c] in &cloth.triangles {
        for (one, other) in [(a, b), (b, c), (c, a)] {
            let length_m = place(one).distance(place(other));
            neighbors[one as usize].push((other, length_m));
            neighbors[other as usize].push((one, length_m));
        }
    }
    let mut lengths_m = vec![f32::INFINITY; cloth.vertices.len()];
    let mut next = BinaryHeap::new();
    for (vertex, _) in is_sewn.iter().enumerate().filter(|&(_, &is_sewn)| is_sewn) {
        lengths_m[vertex] = 0.0;
        next.push(order(0.0, vertex as u32));
    }
    while let Some(Reverse((bits, vertex))) = next.pop() {
        let length_m = f32::from_bits(bits);
        if length_m > lengths_m[vertex as usize] {
            continue;
        }
        for &(to, step_m) in &neighbors[vertex as usize] {
            if length_m + step_m < lengths_m[to as usize] {
                lengths_m[to as usize] = length_m + step_m;
                next.push(order(length_m + step_m, to));
            }
        }
    }
    for (vertex, length_m) in cloth.vertices.iter_mut().zip(lengths_m) {
        vertex.hanging_length_m = if length_m.is_finite() { length_m } else { 0.0 };
    }
}

/// The corners' shares of the triangle's point that is nearest to a place.
fn nearest_shares(place: Vec3, corners: [Vec3; 3]) -> [f32; 3] {
    let [a, b, c] = corners;
    let normal = (b - a).cross(c - a);
    let square = normal.length_squared().max(1e-16);
    let share_c = (b - a).cross(place - a).dot(normal) / square;
    let share_b = (place - a).cross(c - a).dot(normal) / square;
    if share_b >= 0.0 && share_c >= 0.0 && share_b + share_c <= 1.0 {
        return [1.0 - share_b - share_c, share_b, share_c];
    }
    let on_side = |from: Vec3, to: Vec3| {
        let side = to - from;
        ((place - from).dot(side) / side.length_squared().max(1e-12)).clamp(0.0, 1.0)
    };
    let (ab, bc, ca) = (on_side(a, b), on_side(b, c), on_side(c, a));
    let on_sides = [
        [1.0 - ab, ab, 0.0],
        [0.0, 1.0 - bc, bc],
        [ca, 0.0, 1.0 - ca],
    ];
    let distance = |shares: &[f32; 3]| place.distance(point_of(corners, shares));
    let nearest = on_sides
        .into_iter()
        .min_by(|a, b| distance(a).total_cmp(&distance(b)));
    nearest.unwrap_or([1.0, 0.0, 0.0])
}

fn point_of([a, b, c]: [Vec3; 3], shares: &[f32; 3]) -> Vec3 {
    a * shares[0] + b * shares[1] + c * shares[2]
}

/// The distance to the nearest triangle of the cloth, and the skin that holds a place of the bind pose on it.
pub(crate) fn bind_to_cloth(
    cloth: &Cloth,
    place_m: Vec3,
    first_joint: u32,
) -> Option<(f32, SkinnedVertex)> {
    let measured = cloth.triangles.iter().map(|triangle| {
        let corners = triangle.map(|corner| cloth.vertices[corner as usize].position_m.into());
        let shares = nearest_shares(place_m, corners);
        (
            place_m.distance(point_of(corners, &shares)),
            triangle,
            shares,
        )
    });
    let (distance_m, triangle, shares) = measured.min_by(|a, b| a.0.total_cmp(&b.0))?;
    let mut skin = SkinnedVertex {
        joints: [0; 4],
        weights: [0; 4],
    };
    let mut left = 65535_u16;
    for (corner, share) in shares.into_iter().enumerate() {
        let weight = ((share * 65535.0).round() as u16).min(left);
        skin.joints[corner] = (first_joint + triangle[corner]) as u16;
        skin.weights[corner] = weight;
        left -= weight;
    }
    if let Some(heaviest) = skin.weights.iter_mut().max() {
        *heaviest += left;
    }
    Some((distance_m, skin))
}
