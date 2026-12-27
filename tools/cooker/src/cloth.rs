//! Finds the cloth that hangs around the body, like a skirt or a coat, and binds the meshes to it.

use std::cmp::{Ordering, Reverse};
use std::collections::{BTreeMap, BTreeSet, BinaryHeap, HashMap, HashSet};

use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::{Cloth, Skeleton};
use plana_core::math::{Vec3, cross_triangle, max, min, safe_normalize};
use rayon::prelude::*;

use crate::format::{ClothUnderlay, ClothVertex, SkinnedVertex};
use crate::mesh::RawMesh;

const MIN_STRANDS: usize = 3;
/// A vertex with less of its weight on the strands is sewn on.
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

type Triangle = [u32; 3];

/// A point where mesh vertices meet.
struct Point {
    position_m: Vec3,
    normal: Vec3,
    skin: SkinnedVertex,
    /// The share of its weight on the strands.
    hanging_share: f32,
    main_strand: Option<u32>,
}

/// The skinned meshes as one surface.
#[derive(Default)]
struct Surface {
    points: Vec<Point>,
    triangles: Vec<Triangle>,
    /// Per mesh and vertex.
    point_of_vertex: Vec<Vec<u32>>,
}

fn is_below(skeleton: &Skeleton, joint: u32, ancestor: u32) -> bool {
    let above = |&joint: &u32| skeleton.joints[joint as usize].parent;
    std::iter::successors(Some(joint), above).any(|joint| joint == ancestor)
}

/// A strand that points away from the body, such as a hood or a sleeve, does not hang.
fn hangs_down(skeleton: &Skeleton, first: u32, last: u32) -> bool {
    let place_m = |joint: usize| {
        let bind = skeleton.joints[joint].inverse_bind_matrix.inverse();
        bind.0[3].xyz()
    };
    let child = skeleton
        .joints
        .iter()
        .position(|joint| joint.parent == Some(last));
    let along_m = place_m(child.unwrap_or(last as usize)) - place_m(first as usize);
    along_m.dot(Vec3::UP) < -0.6 * along_m.length()
}

/// The strand of each joint, and how many there are. Hair and sleeves are left to the spring bones.
fn list_strands(skeleton: &Skeleton, avatar: &Avatar) -> (Vec<Option<u32>>, usize) {
    const HAIR_AND_SLEEVES: [BoneId; 4] = [
        BoneId::Neck,
        BoneId::Head,
        BoneId::LeftUpperArm,
        BoneId::RightUpperArm,
    ];
    let mut strand_of_joint = vec![None; skeleton.joints.len()];
    let mut count = 0;
    for spring in &avatar.spring_bones.springs {
        let joints: Option<Vec<u32>> = spring
            .joints
            .iter()
            .map(|joint| joint.joint_index)
            .collect();
        let Some(joints) = joints else { continue };
        let (Some(&root), Some(&last)) = (joints.first(), joints.last()) else {
            continue;
        };
        let is_hair_or_sleeve = HAIR_AND_SLEEVES
            .iter()
            .filter_map(|&bone| avatar.joint_index(bone))
            .any(|bone| is_below(skeleton, root, bone));
        if is_hair_or_sleeve || !hangs_down(skeleton, root, last) {
            continue;
        }
        for joint in joints {
            strand_of_joint[joint as usize] = Some(count);
        }
        count += 1;
    }
    (strand_of_joint, count as usize)
}

impl Point {
    fn new(position_m: Vec3, skin: SkinnedVertex, strand_of_joint: &[Option<u32>]) -> Self {
        let mut hanging_share = 0.0;
        let mut share_of_strand = BTreeMap::new();
        for (&joint, &weight) in skin.joints.iter().zip(&skin.weights) {
            if let Some(&Some(strand)) = strand_of_joint.get(usize::from(joint)) {
                let share = f32::from(weight) / 65535.0;
                *share_of_strand.entry(strand).or_insert(0.0) += share;
                hanging_share += share;
            }
        }
        let mut most = STRAND_SHARE;
        let mut main_strand = None;
        for (strand, share) in share_of_strand {
            if share > most {
                most = share;
                main_strand = Some(strand);
            }
        }
        Self {
            position_m,
            normal: Vec3::ZERO,
            skin,
            hanging_share,
            main_strand,
        }
    }
}

fn join_meshes(meshes: &[&mut RawMesh], strand_of_joint: &[Option<u32>]) -> Surface {
    const STEPS_PER_M: f32 = 1e5;
    let mut joined = Surface::default();
    let mut point_at = HashMap::new();
    for mesh in meshes {
        let mut point_of_vertex = Vec::with_capacity(mesh.vertices.len());
        for (vertex, &skin) in mesh.vertices.iter().zip(&mesh.skin_vertices) {
            let grid = vertex
                .position
                .map(|meters| (meters * STEPS_PER_M).round() as i32);
            let point = *point_at.entry(grid).or_insert_with(|| {
                joined
                    .points
                    .push(Point::new(vertex.position.into(), skin, strand_of_joint));
                joined.points.len() as u32 - 1
            });
            joined.points[point as usize].normal += Vec3::from(vertex.normal);
            point_of_vertex.push(point);
        }
        for corners in mesh.indices.as_chunks::<3>().0 {
            let [a, b, c] = corners.map(|corner| point_of_vertex[corner as usize]);
            if a != b && b != c && a != c {
                joined.triangles.push([a, b, c]);
            }
        }
        joined.point_of_vertex.push(point_of_vertex);
    }
    for point in &mut joined.points {
        point.normal = safe_normalize(point.normal, Vec3::UP);
    }
    joined
}

/// The piece that each point belongs to, named by one of its points.
fn find_pieces(joined: &Surface) -> Vec<u32> {
    fn root_of(parents: &mut [u32], mut at: u32) -> u32 {
        while parents[at as usize] != at {
            let above = parents[parents[at as usize] as usize];
            parents[at as usize] = above;
            at = above;
        }
        at
    }
    let count = joined.points.len() as u32;
    let mut parents: Vec<u32> = (0..count).collect();
    for &[a, b, c] in &joined.triangles {
        for other in [b, c] {
            let from = root_of(&mut parents, other);
            parents[from as usize] = root_of(&mut parents, a);
        }
    }
    (0..count).map(|at| root_of(&mut parents, at)).collect()
}

/// The pieces that enough strands move.
fn find_cloth_pieces(joined: &Surface, piece_of_point: &[u32]) -> HashSet<u32> {
    let mut strands_on_piece: HashMap<u32, BTreeSet<u32>> = HashMap::new();
    for (point, &piece) in joined.points.iter().zip(piece_of_point) {
        if let Some(strand) = point.main_strand {
            strands_on_piece.entry(piece).or_default().insert(strand);
        }
    }
    strands_on_piece
        .into_iter()
        .filter(|(_, strands)| strands.len() >= MIN_STRANDS)
        .map(|(piece, _)| piece)
        .collect()
}

/// Of two layers back to back, the one that faces the middle of the body only follows the other.
fn find_lining(joined: &Surface, cloth: &[u32], middle_m: Vec3) -> HashSet<u32> {
    let is_lining = |at: &u32| {
        let inside = &joined.points[*at as usize];
        let from_middle = (inside.position_m - middle_m) * Vec3::new(1.0, 0.0, 1.0);
        inside.normal.dot(from_middle) < 0.0
            && cloth.iter().any(|&other| {
                let outside = &joined.points[other as usize];
                (inside.position_m - outside.position_m).length() < LINING_DISTANCE_M
                    && outside.normal.dot(inside.normal) < -0.4
            })
    };
    cloth.par_iter().copied().filter(is_lining).collect()
}

/// The way along the cloth from each vertex to the nearest sewn one.
fn measure_hanging_lengths(positions_m: &[Vec3], indices: &[u32], is_sewn: &[bool]) -> Vec<f32> {
    #[derive(PartialEq)]
    struct Step {
        length_m: f32,
        at: u32,
    }
    impl Eq for Step {}
    impl PartialOrd for Step {
        fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
            Some(self.cmp(other))
        }
    }
    impl Ord for Step {
        fn cmp(&self, other: &Self) -> Ordering {
            let by_length = self.length_m.total_cmp(&other.length_m);
            by_length.then(self.at.cmp(&other.at))
        }
    }
    let mut neighbors = vec![Vec::new(); positions_m.len()];
    for &[a, b, c] in indices.as_chunks::<3>().0 {
        for (from, to) in [(a, b), (b, c), (c, a)] {
            neighbors[from as usize].push(to);
            neighbors[to as usize].push(from);
        }
    }
    let mut lengths_m = vec![f32::MAX; positions_m.len()];
    let mut next = BinaryHeap::new();
    for (at, _) in is_sewn.iter().enumerate().filter(|(_, sewn)| **sewn) {
        lengths_m[at] = 0.0;
        next.push(Reverse(Step {
            length_m: 0.0,
            at: at as u32,
        }));
    }
    while let Some(Reverse(Step { length_m, at })) = next.pop() {
        if length_m > lengths_m[at as usize] {
            continue;
        }
        for &to in &neighbors[at as usize] {
            let step_m = (positions_m[to as usize] - positions_m[at as usize]).length();
            let through_m = length_m + step_m;
            if through_m < lengths_m[to as usize] {
                lengths_m[to as usize] = through_m;
                next.push(Reverse(Step {
                    length_m: through_m,
                    at: to,
                }));
            }
        }
    }
    // A part that nothing holds stays with the bones.
    for length_m in &mut lengths_m {
        if *length_m == f32::MAX {
            *length_m = 0.0;
        }
    }
    lengths_m
}

fn weighted([a, b, c]: [Vec3; 3], weights: Vec3) -> Vec3 {
    a * weights.x + b * weights.y + c * weights.z
}

/// The weights of a triangle's corners at its point nearest to a place.
fn nearest_corner_weights(place: Vec3, corners: [Vec3; 3]) -> Vec3 {
    let [a, b, c] = corners;
    let (ab, ac) = (b - a, c - a);
    let on_edge = |from: Vec3, to: Vec3| {
        let along = to - from;
        ((place - from).dot(along) / max(along.dot(along), 1e-12)).clamp(0.0, 1.0)
    };
    let normal = ab.cross(ac);
    let area_squared = max(normal.dot(normal), 1e-16);
    let weight_c = ab.cross(place - a).dot(normal) / area_squared;
    let weight_b = (place - a).cross(ac).dot(normal) / area_squared;
    if weight_b >= 0.0 && weight_c >= 0.0 && weight_b + weight_c <= 1.0 {
        return Vec3::new(1.0 - weight_b - weight_c, weight_b, weight_c);
    }
    let (on_ab, on_bc, on_ca) = (on_edge(a, b), on_edge(b, c), on_edge(c, a));
    let candidates = [
        Vec3::new(1.0 - on_ab, on_ab, 0.0),
        Vec3::new(0.0, 1.0 - on_bc, on_bc),
        Vec3::new(on_ca, 0.0, 1.0 - on_ca),
    ];
    let distance = |weights: Vec3| (weighted(corners, weights) - place).length();
    let nearer = |best, other| {
        if distance(other) < distance(best) {
            other
        } else {
            best
        }
    };
    candidates
        .into_iter()
        .reduce(nearer)
        .unwrap_or(candidates[0])
}

fn bind_to_triangle(cloth_joints: Triangle, weights: Vec3) -> SkinnedVertex {
    let mut skin = SkinnedVertex {
        joints: [0; 4],
        weights: [0; 4],
    };
    let mut left = 65535;
    for (corner, share) in weights.to_array().into_iter().enumerate() {
        let given = min((share * 65535.0).round() as u32, left);
        skin.joints[corner] = cloth_joints[corner] as u16;
        skin.weights[corner] = given as u16;
        left -= given;
    }
    let mut heaviest = 0;
    for corner in 1..4 {
        if skin.weights[corner] > skin.weights[heaviest] {
            heaviest = corner;
        }
    }
    skin.weights[heaviest] += left as u16;
    skin
}

/// Binds a place of the bind pose to the nearest triangle of the cloth. Returns how far it is from there.
pub fn bind_to_cloth(cloth: &Cloth, place_m: Vec3, first_cloth_joint: u32) -> (f32, SkinnedVertex) {
    let mut nearest_m = f32::MAX;
    let mut nearest = None;
    for corners in cloth.indices.as_chunks::<3>().0 {
        let positions = corners.map(|corner| cloth.vertices[corner as usize].position_m.into());
        let weights = nearest_corner_weights(place_m, positions);
        let distance_m = (weighted(positions, weights) - place_m).length();
        if distance_m < nearest_m {
            nearest_m = distance_m;
            nearest = Some((corners, weights));
        }
    }
    let skin = nearest.map_or_else(SkinnedVertex::default, |(corners, weights)| {
        bind_to_triangle(corners.map(|corner| first_cloth_joint + corner), weights)
    });
    (nearest_m, skin)
}

/// For each point the one that stands for it.
fn merge_steps(joined: &Surface, triangles: &[Triangle]) -> Vec<u32> {
    let position_m = |at: u32| joined.points[at as usize].position_m;
    let mut steps = Vec::new();
    for &[a, b, c] in triangles {
        for (from, to) in [(a, b), (b, c), (c, a)] {
            let ends = (from.min(to), from.max(to));
            let length_m = (position_m(ends.1) - position_m(ends.0)).length();
            if length_m < STEP_M {
                steps.push((length_m, ends));
            }
        }
    }
    steps.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
    let mut stands_for: Vec<u32> = (0..joined.points.len() as u32).collect();
    let mut has_others = vec![false; joined.points.len()];
    for (_, (first, second)) in steps {
        let share = |at: u32| joined.points[at as usize].hanging_share;
        let (kept, dropped) = if share(first) <= share(second) {
            (first, second)
        } else {
            (second, first)
        };
        if stands_for[kept as usize] == kept
            && stands_for[dropped as usize] == dropped
            && !has_others[dropped as usize]
        {
            stands_for[dropped as usize] = kept;
            has_others[kept as usize] = true;
        }
    }
    stands_for
}

fn build_cloth(joined: &Surface, is_on_cloth: impl Fn(u32) -> bool, middle_m: Vec3) -> Cloth {
    let is_touched = |at: u32| joined.points[at as usize].hanging_share > TOUCHED_SHARE;
    let hanging: Vec<u32> = (0..joined.points.len() as u32)
        .filter(|&at| is_on_cloth(at) && is_touched(at))
        .collect();
    let lining = find_lining(joined, &hanging, middle_m);
    let belongs = |corners: &&Triangle| {
        is_on_cloth(corners[0])
            && corners.iter().any(|&at| is_touched(at))
            && !corners.iter().any(|at| lining.contains(at))
    };
    let triangles: Vec<Triangle> = joined.triangles.iter().filter(belongs).copied().collect();
    let stands_for = merge_steps(joined, &triangles);

    let mut cloth = Cloth::default();
    let mut added = HashSet::new();
    let mut vertex_of_point = HashMap::new();
    let mut positions_m = Vec::new();
    let mut is_sewn = Vec::new();
    for original in triangles {
        let corners = original.map(|at| stands_for[at as usize]);
        let mut sorted = corners;
        sorted.sort_unstable();
        if sorted[0] == sorted[1] || sorted[1] == sorted[2] || !added.insert(sorted) {
            continue;
        }
        for at in corners {
            let vertex = *vertex_of_point.entry(at).or_insert_with(|| {
                let source = &joined.points[at as usize];
                cloth.vertices.push(ClothVertex {
                    position_m: source.position_m.to_array(),
                    hanging_length_m: 0.0,
                    skin: source.skin,
                });
                positions_m.push(source.position_m);
                is_sewn.push(source.hanging_share < SEWN_SHARE);
                cloth.vertices.len() as u32 - 1
            });
            cloth.indices.push(vertex);
        }
    }
    let lengths_m = measure_hanging_lengths(&positions_m, &cloth.indices, &is_sewn);
    for (vertex, length_m) in cloth.vertices.iter_mut().zip(lengths_m) {
        vertex.hanging_length_m = length_m;
    }
    cloth
}

/// How far under the cloth a point lies whose surface faces it, up to `UNDERLAY_DEPTH_M`.
fn find_gap_m(cloth: &Cloth, under: &Point) -> f32 {
    let mut gap_m = UNDERLAY_DEPTH_M;
    for corners in cloth.indices.as_chunks::<3>().0 {
        let positions = corners.map(|corner| cloth.vertices[corner as usize].position_m.into());
        let hit = cross_triangle(under.position_m, under.normal, positions);
        if hit.is_inside() && hit.along > TOUCHING_M {
            gap_m = min(gap_m, hit.along);
        }
    }
    gap_m
}

/// What the cloth covers: points a little inside it whose surface faces it.
fn find_underlay(
    joined: &Surface,
    skin_of_point: &[Option<SkinnedVertex>],
    cloth: &Cloth,
) -> Vec<ClothUnderlay> {
    let gaps_m: Vec<f32> = joined
        .points
        .par_iter()
        .zip(skin_of_point)
        .map(|(under, skin)| skin.map_or_else(|| find_gap_m(cloth, under), |_| UNDERLAY_DEPTH_M))
        .collect();
    let mut nearest_in_cell: BTreeMap<[i32; 3], ClothUnderlay> = BTreeMap::new();
    for (under, gap_m) in joined.points.iter().zip(gaps_m) {
        if gap_m >= UNDERLAY_DEPTH_M {
            continue;
        }
        let cell = (under.position_m / UNDERLAY_SPACING_M)
            .to_array()
            .map(|along| along.floor() as i32);
        let place = ClothUnderlay {
            position_m: under.position_m.to_array(),
            gap_m,
            normal: under.normal.to_array(),
            padding0: 0.0,
            skin: under.skin,
        };
        let nearest = nearest_in_cell.entry(cell).or_insert(place);
        if gap_m < nearest.gap_m {
            *nearest = place;
        }
    }
    nearest_in_cell.into_values().collect()
}

/// Finds a surface that three or more spring bone strands move. The vertices on it, and on the pockets, linings and
/// trims beside it, then follow the cloth's vertices in place of the bones. Empty when the model has no such cloth.
/// `meshes` are the skinned meshes of the model, all in the skeleton's bind pose.
pub fn cook_cloth(skeleton: &Skeleton, avatar: &Avatar, meshes: &mut [&mut RawMesh]) -> Cloth {
    let (strand_of_joint, strand_count) = list_strands(skeleton, avatar);
    let Some(hips) = avatar.joint_index(BoneId::Hips) else {
        return Cloth::default();
    };
    if strand_count < MIN_STRANDS {
        return Cloth::default();
    }
    let joined = join_meshes(meshes, &strand_of_joint);
    let piece_of_point = find_pieces(&joined);
    let cloth_pieces = find_cloth_pieces(&joined, &piece_of_point);
    if cloth_pieces.is_empty() {
        return Cloth::default();
    }
    let is_on_cloth = |at: u32| cloth_pieces.contains(&piece_of_point[at as usize]);
    let hips_bind = skeleton.joints[hips as usize].inverse_bind_matrix.inverse();
    let mut cloth = build_cloth(&joined, is_on_cloth, hips_bind.0[3].xyz());

    let first_joint = skeleton.joints.len() as u32;
    let bind = |(at, point): (usize, &Point)| {
        if point.hanging_share <= TOUCHED_SHARE {
            return None;
        }
        let (distance_m, skin) = bind_to_cloth(&cloth, point.position_m, first_joint);
        (is_on_cloth(at as u32) || distance_m < TRIM_DISTANCE_M).then_some(skin)
    };
    let skin_of_point: Vec<Option<SkinnedVertex>> =
        joined.points.par_iter().enumerate().map(bind).collect();
    cloth.underlay = find_underlay(&joined, &skin_of_point, &cloth);
    for (mesh, points) in meshes.iter_mut().zip(&joined.point_of_vertex) {
        for (skin, &point) in mesh.skin_vertices.iter_mut().zip(points) {
            if let Some(on_cloth) = skin_of_point[point as usize] {
                *skin = on_cloth;
            }
        }
    }
    cloth
}
