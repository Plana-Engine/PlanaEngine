//! Folds cloth by a wrinkle mesh (Müller and Chentanez 2010): a fine copy of a garment is held near where the bones
//! put it and relaxed to its lengths at rest.

use std::collections::{BTreeMap, HashMap, HashSet};

use plana_core::math::{Quat, Vec3, Vec3A, safe_normalize, shortest_arc_rotation};
use rand_mt::Mt;

#[derive(Clone, Copy, Debug)]
pub struct WrinkleSettings {
    /// How often each edge is halved.
    pub levels: usize,
    /// The larger, the wider the folds.
    pub bending: f32,
    /// How much of its length an edge can lose before it pushes back.
    pub slack: f32,
    /// The part of the way back to the skinned place in each step.
    pub pull: f32,
    pub highest_m: f32,
    pub farthest_slide_m: f32,
    pub steps: usize,
}

/// How a joint moves the mesh from its rest.
#[derive(Clone, Copy, Debug)]
pub struct JointMove {
    pub turn: Quat,
    pub offset_m: Vec3,
}

#[derive(Clone, Debug, Default)]
pub struct WrinkleInput {
    pub triangles: Vec<[usize; 3]>,
    pub positions_m: Vec<Vec3>,
    pub normals: Vec<Vec3>,
    /// The joints of each point and their weights.
    pub weights: Vec<Vec<(usize, f32)>>,
}

/// The folds at each point of the finest mesh.
#[derive(Clone, Debug, Default)]
pub struct Folds {
    /// The normal of the folded cloth, turned back to where the mesh rests, without its part along the normal there.
    pub slopes: Vec<Vec3>,
    pub depths_m: Vec<f32>,
}

/// Holds two points at a distance: the ends of an edge, or the far corners of the two triangles beside one.
#[derive(Clone, Copy, Debug)]
struct Spring {
    ends: [u32; 2],
    length_m: f32,
    shortest_m: f32,
}

#[derive(Default)]
struct Level {
    input: WrinkleInput,
    edges: Vec<Spring>,
    /// Across the edges.
    folds: Vec<Spring>,
    /// Edges with a triangle on one side only.
    borders: HashSet<[u32; 2]>,
    /// The ends of the edge that each point halves, for the points that are new in this level.
    parents: Vec<[u32; 2]>,
    neighbor_counts: Vec<f32>,
    mean_edge_m: f32,
}

/// The part of the cloth that has to be relaxed.
struct Region {
    edges: Vec<Spring>,
    folds: Vec<Spring>,
    points: Vec<usize>,
}

/// A pose with its folds.
pub struct FoldedCloth {
    skinned: Skinned,
    points_m: Vec<Vec3>,
}

/// Where the bones put the points.
struct Skinned {
    positions_m: Vec<Vec3>,
    normals: Vec<Vec3>,
    /// From the rest to there. The mean turn of the bones and then the shortest way onto the normal: neighbors get the
    /// same turn however much the cloth is sheared or squashed.
    turns: Vec<Quat>,
}

pub struct WrinkleMesh {
    settings: WrinkleSettings,
    coarser: Vec<Level>,
    finest: Level,
    /// Around each point of the finest mesh at rest.
    areas_m2: Vec<f32>,
}

fn ends_of([a, b]: [usize; 2]) -> [u32; 2] {
    [a.min(b) as u32, a.max(b) as u32]
}

/// The far corners of the triangles at each edge.
fn find_edges(triangles: &[[usize; 3]]) -> BTreeMap<[u32; 2], Vec<usize>> {
    let mut corners_of_edge: BTreeMap<_, Vec<usize>> = BTreeMap::new();
    for &[a, b, c] in triangles {
        for (ends, far) in [([a, b], c), ([b, c], a), ([c, a], b)] {
            corners_of_edge.entry(ends_of(ends)).or_default().push(far);
        }
    }
    corners_of_edge
}

/// Orders springs so that those of a run share no point. One after another in the order of the mesh, they would push
/// the cloth to one side; in a run each finds its points where the last run left them.
fn order_in_runs(springs: &mut [Spring], point_count: usize) {
    let mut runs_at_point = vec![0u64; point_count];
    springs.sort_by_cached_key(|spring| {
        let [a, b] = spring.ends.map(|end| end as usize);
        let run = (runs_at_point[a] | runs_at_point[b])
            .trailing_ones()
            .min(63);
        runs_at_point[a] |= 1 << run;
        runs_at_point[b] |= 1 << run;
        run
    });
}

fn find_normals(triangles: &[[usize; 3]], positions_m: &[Vec3]) -> Vec<Vec3> {
    let mut normals = vec![Vec3::ZERO; positions_m.len()];
    for corners in triangles {
        let [a, b, c] = corners.map(|corner| positions_m[corner]);
        let normal = (b - a).cross(c - a);
        corners.iter().for_each(|&corner| normals[corner] += normal);
    }
    normals
        .into_iter()
        .map(plana_core::math::Vec3::normalize_or_zero)
        .collect()
}

/// The point between two others on the round surface that their normals stand on.
fn point_between(input: &WrinkleInput, [a, b]: [usize; 2]) -> Vec3 {
    let middle = input.positions_m[a].midpoint(input.positions_m[b]);
    let on_plane = |point: usize| {
        let normal = input.normals[point];
        middle - normal * (middle - input.positions_m[point]).dot(normal)
    };
    middle * 0.4 + (on_plane(a) + on_plane(b)) * 0.3
}

fn mix_weights(a: &[(usize, f32)], b: &[(usize, f32)]) -> Vec<(usize, f32)> {
    let mut mixed: Vec<(usize, f32)> = a
        .iter()
        .map(|&(joint, weight)| (joint, 0.5 * weight))
        .collect();
    for &(joint, weight) in b {
        match mixed.iter_mut().find(|(known, _)| *known == joint) {
            Some((_, sum)) => *sum += 0.5 * weight,
            None => mixed.push((joint, 0.5 * weight)),
        }
    }
    mixed
}

fn split(level: &Level) -> Level {
    let input = &level.input;
    let mut parents: Vec<_> = level.edges.iter().map(|edge| edge.ends).collect();
    // Neighbors get numbers close to each other, and so lie close in memory.
    parents.sort_unstable();
    let first = input.positions_m.len();
    let mut finer = input.clone();
    let mut middles = HashMap::with_capacity(parents.len());
    for (index, &ends) in parents.iter().enumerate() {
        let [a, b] = ends.map(|end| end as usize);
        middles.insert(ends, first + index);
        finer.positions_m.push(if level.borders.contains(&ends) {
            input.positions_m[a].midpoint(input.positions_m[b])
        } else {
            point_between(input, [a, b])
        });
        let normal = (input.normals[a] + input.normals[b]).normalize_or_zero();
        finer.normals.push(normal);
        finer
            .weights
            .push(mix_weights(&input.weights[a], &input.weights[b]));
    }
    let middle_of = |a: usize, b: usize| middles[&ends_of([a, b])];
    finer.triangles = input
        .triangles
        .iter()
        .flat_map(|&[a, b, c]| {
            let (ab, bc, ca) = (middle_of(a, b), middle_of(b, c), middle_of(c, a));
            [[a, ab, ca], [ab, b, bc], [ca, bc, c], [ab, bc, ca]]
        })
        .collect();
    Level::new(finer, parents)
}

/// The shares of a triangle's corners at the corners of each of the triangles that `levels` splits make of it.
pub fn split_shares(levels: usize) -> Vec<[Vec3; 3]> {
    let mut shares = vec![[Vec3::X, Vec3::Y, Vec3::Z]];
    for _ in 0..levels {
        shares = shares
            .into_iter()
            .flat_map(|[a, b, c]| {
                let (ab, bc, ca) = (a.midpoint(b), b.midpoint(c), c.midpoint(a));
                [[a, ab, ca], [ab, b, bc], [ca, bc, c], [ab, bc, ca]]
            })
            .collect();
    }
    shares
}

impl Level {
    fn new(input: WrinkleInput, parents: Vec<[u32; 2]>) -> Self {
        let spring = |ends: [u32; 2]| {
            let [a, b] = ends.map(|end| input.positions_m[end as usize]);
            Spring {
                ends,
                length_m: a.distance(b),
                shortest_m: a.distance(b),
            }
        };
        let (mut edges, mut folds, mut borders) = (Vec::new(), Vec::new(), HashSet::new());
        for (ends, corners) in find_edges(&input.triangles) {
            edges.push(spring(ends));
            if let [first, second, ..] = corners[..] {
                folds.push(spring([first as u32, second as u32]));
            } else {
                borders.insert(ends);
            }
        }
        let point_count = input.positions_m.len();
        order_in_runs(&mut edges, point_count);
        order_in_runs(&mut folds, point_count);
        let mut neighbor_counts = vec![0.0; point_count];
        for end in edges.iter().flat_map(|edge| edge.ends) {
            neighbor_counts[end as usize] += 1.0;
        }
        let mean_edge_m =
            edges.iter().map(|edge| edge.length_m).sum::<f32>() / edges.len().max(1) as f32;
        Self {
            input,
            edges,
            folds,
            borders,
            parents,
            neighbor_counts,
            mean_edge_m,
        }
    }

    fn skin(&self, moves: &[JointMove]) -> Skinned {
        let points = self.input.positions_m.iter().zip(&self.input.weights);
        let positions_m: Vec<Vec3> = points
            .map(|(&point, weights)| {
                let moved = |&(joint, weight): &(usize, f32)| {
                    (moves[joint].turn * point + moves[joint].offset_m) * weight
                };
                weights.iter().map(moved).sum()
            })
            .collect();
        let normals = find_normals(&self.input.triangles, &positions_m);
        let turns = self
            .input
            .weights
            .iter()
            .zip(&self.input.normals)
            .zip(&normals)
            .map(|((weights, &rest), &normal)| {
                let mean = mean_turn(weights, moves);
                shortest_arc_rotation(mean * rest, safe_normalize(normal, mean * rest)) * mean
            })
            .collect();
        Skinned {
            positions_m,
            normals,
            turns,
        }
    }

    /// Cloth hangs smooth in this pose: what it presses together is no fold.
    fn allow_shortening_of(&mut self, moves: &[JointMove]) {
        let points_m = self.skin(moves).positions_m;
        for spring in self.edges.iter_mut().chain(&mut self.folds) {
            let [a, b] = spring.ends.map(|end| points_m[end as usize]);
            spring.shortest_m = spring.shortest_m.min(a.distance(b));
        }
    }

    /// `coarser_away_m`: how far the folds of the level before moved its points, none for the first one.
    fn start(&self, skinned: &Skinned, coarser_away_m: &[Vec3], random: &mut Mt) -> Vec<Vec3> {
        /// Perfectly even cloth would only shrink.
        const UNEVENNESS: f32 = 0.3;
        let away = |point: usize| coarser_away_m.get(point).copied().unwrap_or_default();
        let between = self.parents.iter().map(|ends| {
            let [a, b] = ends.map(|end| away(end as usize));
            a.midpoint(b)
        });
        let old_count = skinned.positions_m.len() - self.parents.len();
        let away_m = (0..old_count).map(away).chain(between);
        let places = skinned.positions_m.iter().zip(&skinned.normals);
        places
            .zip(away_m)
            .map(|((&place, &normal), away)| {
                let height = random.next_u32() as f32 / u32::MAX as f32 - 0.6;
                place + away + normal * (UNEVENNESS * self.mean_edge_m * height)
            })
            .collect()
    }

    fn relax(
        &self,
        points_m: &mut [Vec3],
        skinned: &Skinned,
        region: &Region,
        settings: &WrinkleSettings,
        steps: usize,
    ) {
        const STRETCHED_FOLD_STIFFNESS: f32 = 0.2;
        // Bending gets stiffer with a finer mesh, so that the folds stay as wide.
        let stiffness = settings.bending / (settings.bending + self.mean_edge_m.powi(4));
        let aligned =
            |vectors: &[Vec3]| -> Vec<Vec3A> { vectors.iter().map(|&v| v.into()).collect() };
        let places = aligned(&skinned.positions_m);
        let normals = aligned(&skinned.normals);
        let mut moving = aligned(points_m);
        for _ in 0..steps {
            for edge in &region.edges {
                pull_together(&mut moving, edge, settings.slack, 1.0, 1.0);
            }
            for fold in &region.folds {
                pull_together(
                    &mut moving,
                    fold,
                    settings.slack,
                    STRETCHED_FOLD_STIFFNESS,
                    stiffness,
                );
            }
            for &point in &region.points {
                moving[point] = hold(moving[point], places[point], normals[point], settings);
            }
        }
        for (point, moved) in points_m.iter_mut().zip(moving) {
            *point = moved.into();
        }
    }

    /// The cloth that one pose moves to another place than the other does, and what is around it.
    fn region_between(&self, from: &Skinned, to: &Skinned) -> Region {
        const MOVED_M: f32 = 1e-5;
        /// Folds pull at the cloth beside them.
        const ROUNDS: usize = 15;
        let places = from.positions_m.iter().zip(&to.positions_m);
        let mut moves: Vec<bool> = places.map(|(a, b)| a.distance(*b) > MOVED_M).collect();
        let is_near = |moves: &[bool], spring: &Spring| {
            let [a, b] = spring.ends;
            moves[a as usize] || moves[b as usize]
        };
        for _ in 0..ROUNDS {
            let last = moves.clone();
            for edge in self.edges.iter().filter(|edge| is_near(&last, edge)) {
                edge.ends.iter().for_each(|&end| moves[end as usize] = true);
            }
        }
        let near = |springs: &[Spring]| {
            let near = springs.iter().filter(|spring| is_near(&moves, spring));
            near.copied().collect()
        };
        Region {
            edges: near(&self.edges),
            folds: near(&self.folds),
            points: (0..moves.len()).filter(|&point| moves[point]).collect(),
        }
    }

    fn everywhere(&self) -> Region {
        Region {
            edges: self.edges.clone(),
            folds: self.folds.clone(),
            points: (0..self.input.positions_m.len()).collect(),
        }
    }

    fn average_neighbors<T>(&self, values: &mut Vec<T>)
    where
        T: Copy + Default + std::ops::AddAssign + std::ops::Div<f32, Output = T>,
    {
        let mut sums = vec![T::default(); values.len()];
        for edge in &self.edges {
            let [a, b] = edge.ends.map(|end| end as usize);
            sums[a] += values[b];
            sums[b] += values[a];
        }
        for (sum, count) in sums.iter_mut().zip(&self.neighbor_counts) {
            *sum = *sum / count.max(1.0);
        }
        *values = sums;
    }

    fn areas_around(&self, positions_m: &[Vec3]) -> Vec<f32> {
        const ROUNDS: usize = 30;
        let mut areas_m2 = vec![0.0; positions_m.len()];
        for corners in &self.input.triangles {
            let [a, b, c] = corners.map(|corner| positions_m[corner]);
            let area_m2 = (b - a).cross(c - a).length();
            corners
                .iter()
                .for_each(|&corner| areas_m2[corner] += area_m2);
        }
        for _ in 0..ROUNDS {
            self.average_neighbors(&mut areas_m2);
        }
        areas_m2
    }

    /// Where the bones squash the cloth flat, folds have no room: there it gets the mean of the normals around.
    fn smooth_squashed_cloth(
        &self,
        normals: &mut [Vec3],
        skinned: &Skinned,
        rest_areas_m2: &[f32],
    ) {
        const ROUNDS: usize = 60;
        const SQUASHED: f32 = 0.45;
        const FREE: f32 = 0.8;
        let areas_m2 = self.areas_around(&skinned.positions_m);
        let mut means = normals.to_vec();
        for _ in 0..ROUNDS {
            self.average_neighbors(&mut means);
            means
                .iter_mut()
                .for_each(|mean| *mean = mean.normalize_or_zero());
        }
        let shares = areas_m2.iter().zip(rest_areas_m2);
        for ((normal, mean), (area_m2, rest_m2)) in normals.iter_mut().zip(means).zip(shares) {
            let share = smoothstep(SQUASHED, FREE, area_m2 / (rest_m2 + 1e-12));
            *normal = mean.lerp(*normal, share).normalize_or_zero();
        }
    }

    fn measure_folds(&self, points_m: &[Vec3], skinned: &Skinned, rest_areas_m2: &[f32]) -> Folds {
        const DEPTH_ROUNDS: usize = 12;
        let mut normals = find_normals(&self.input.triangles, points_m);
        self.smooth_squashed_cloth(&mut normals, skinned, rest_areas_m2);
        let mut means_m = points_m.to_vec();
        for _ in 0..DEPTH_ROUNDS {
            self.average_neighbors(&mut means_m);
        }
        let depths_m = means_m.iter().zip(points_m).zip(&normals);
        let slopes = normals
            .iter()
            .zip(&skinned.turns)
            .zip(&self.input.normals)
            .map(|((&normal, turn), &rest)| (turn.inverse() * normal).reject_from_normalized(rest));
        Folds {
            slopes: slopes.collect(),
            depths_m: depths_m
                .map(|((mean, point), normal)| (mean - point).dot(*normal))
                .collect(),
        }
    }
}

pub fn smoothstep(low: f32, high: f32, value: f32) -> f32 {
    let share = ((value - low) / (high - low)).clamp(0.0, 1.0);
    share * share * (3.0 - 2.0 * share)
}

/// Moves both points toward the length of the spring. Up to `slack` it pushes back only when shorter than ever.
fn pull_together(
    points_m: &mut [Vec3A],
    spring: &Spring,
    slack: f32,
    stretched_stiffness: f32,
    stiffness: f32,
) {
    let [a, b] = spring.ends.map(|end| end as usize);
    let between = points_m[b] - points_m[a];
    let length_m = between.length();
    let too_long_m = (length_m - spring.length_m).max(0.0) * stretched_stiffness;
    let too_short_m = (length_m - spring.shortest_m * slack).min(0.0);
    let step = between * (0.5 * stiffness * (too_long_m + too_short_m) / length_m.max(1e-9));
    points_m[a] += step;
    points_m[b] -= step;
}

/// Pulls a point back to its skinned place and keeps it near.
fn hold(point: Vec3A, place: Vec3A, normal: Vec3A, settings: &WrinkleSettings) -> Vec3A {
    /// Any farther, and it would sink into the body.
    const DEEPEST_M: f32 = 0.004;
    let away = point - place;
    let height_m = away.dot(normal);
    let slide = (away - normal * height_m) * (1.0 - 0.5 * settings.pull);
    let height_m = height_m * (1.0 - settings.pull);
    place
        + slide.clamp_length_max(settings.farthest_slide_m)
        + normal * height_m.clamp(-DEEPEST_M, settings.highest_m)
}

fn mean_turn(weights: &[(usize, f32)], moves: &[JointMove]) -> Quat {
    let heaviest = weights.iter().max_by(|a, b| a.1.total_cmp(&b.1));
    let Some(&(heaviest, _)) = heaviest else {
        return Quat::IDENTITY;
    };
    let main = moves[heaviest].turn;
    let mut sum = Quat::from_xyzw(0.0, 0.0, 0.0, 0.0);
    for &(joint, weight) in weights {
        let turn = moves[joint].turn;
        sum += turn
            * if turn.dot(main) < 0.0 {
                -weight
            } else {
                weight
            };
    }
    sum.normalize()
}

impl WrinkleMesh {
    /// `smooth_pose` is the one in which the cloth hangs smooth.
    pub fn new(input: &WrinkleInput, smooth_pose: &[JointMove], settings: WrinkleSettings) -> Self {
        let whole = Level::new(input.clone(), Vec::new());
        // Too coarse for any fold.
        let first = split(&whole);
        let split_again = |level: &Level| {
            let mut finer = split(level);
            finer.allow_shortening_of(smooth_pose);
            finer
        };
        let mut finest = split_again(&first);
        let mut coarser = Vec::new();
        for _ in 2..settings.levels {
            let finer = split_again(&finest);
            coarser.push(std::mem::replace(&mut finest, finer));
        }
        Self {
            settings,
            coarser,
            areas_m2: finest.areas_around(&finest.input.positions_m),
            finest,
        }
    }

    /// The finest mesh. Its triangles are in the order of `split_shares`.
    pub fn finest(&self) -> &WrinkleInput {
        &self.finest.input
    }

    /// The mean of the surroundings of each point of the finest mesh.
    pub fn smooth(&self, values: &mut Vec<f32>) {
        const ROUNDS: usize = 40;
        for _ in 0..ROUNDS {
            self.finest.average_neighbors(values);
        }
    }

    pub fn fold_rest_pose(&self, pose: &[JointMove]) -> FoldedCloth {
        let skinned = self.finest.skin(pose);
        let mut points_m = self.start_folds(pose, &skinned);
        let everywhere = self.finest.everywhere();
        let steps = self.settings.steps;
        self.finest
            .relax(&mut points_m, &skinned, &everywhere, &self.settings, steps);
        FoldedCloth { skinned, points_m }
    }

    pub fn measure(&self, cloth: &FoldedCloth) -> Folds {
        self.finest
            .measure_folds(&cloth.points_m, &cloth.skinned, &self.areas_m2)
    }

    /// Each pose is solved from the folds of the one before it. Cloth that lies as in the rest pose keeps its folds.
    pub fn solve_chain(&self, rest: &FoldedCloth, poses: &[Vec<JointMove>]) -> Vec<Folds> {
        let finest = &self.finest;
        let mut last: Option<FoldedCloth> = None;
        let mut solved = Vec::new();
        for pose in poses {
            let skinned = finest.skin(pose);
            let before = last.as_ref().unwrap_or(rest);
            let region = finest.region_between(&before.skinned, &skinned);
            let mut points_m = before.points_m.clone();
            let steps = if last.is_none() {
                let started_m = self.start_folds(pose, &skinned);
                for &point in &region.points {
                    points_m[point] = started_m[point];
                }
                self.settings.steps
            } else {
                for &point in &region.points {
                    let away_m = points_m[point] - before.skinned.positions_m[point];
                    let away_m = before.skinned.turns[point].inverse() * away_m;
                    points_m[point] = skinned.positions_m[point] + skinned.turns[point] * away_m;
                }
                self.settings.steps / 2
            };
            finest.relax(&mut points_m, &skinned, &region, &self.settings, steps);
            let cloth = FoldedCloth { skinned, points_m };
            solved.push(self.measure(&cloth));
            last = Some(cloth);
        }
        solved
    }

    /// The finest mesh with the wide folds that the coarser ones find.
    fn start_folds(&self, pose: &[JointMove], skinned: &Skinned) -> Vec<Vec3> {
        let mut random = Mt::new(3);
        let mut away_m = Vec::new();
        for level in &self.coarser {
            let skinned = level.skin(pose);
            let mut points_m = level.start(&skinned, &away_m, &mut random);
            let steps = self.settings.steps;
            level.relax(
                &mut points_m,
                &skinned,
                &level.everywhere(),
                &self.settings,
                steps,
            );
            let places = points_m.iter().zip(&skinned.positions_m);
            away_m = places.map(|(point, place)| point - place).collect();
        }
        self.finest.start(skinned, &away_m, &mut random)
    }
}
