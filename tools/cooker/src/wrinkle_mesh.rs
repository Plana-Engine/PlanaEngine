//! Folds cloth by a wrinkle mesh (Müller and Chentanez 2010): a fine copy of a garment is held near where the bones
//! put it and relaxed to its lengths at rest.

use std::collections::HashMap;

use plana_core::math::{Quat, Vec3, safe_normalize, shortest_arc_rotation};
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

#[derive(Clone, Copy, Debug)]
struct Edge {
    ends: [usize; 2],
    length_m: f32,
    shortest_m: f32,
    fold: Option<Hinge>,
}

/// The far corners of the two triangles of an edge.
#[derive(Clone, Copy, Debug)]
struct Hinge {
    corners: [usize; 2],
    length_m: f32,
    shortest_m: f32,
}

#[derive(Default)]
struct Level {
    input: WrinkleInput,
    edges: Vec<Edge>,
    /// The ends of the edge that each point halves, for the points that are new in this level.
    parents: Vec<[usize; 2]>,
    neighbor_counts: Vec<f32>,
    mean_edge_m: f32,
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
}

fn find_edges(triangles: &[[usize; 3]], positions_m: &[Vec3]) -> Vec<Edge> {
    let mut corners_of_edge: HashMap<[usize; 2], Vec<usize>> = HashMap::new();
    let mut ends_in_order = Vec::new();
    for &[a, b, c] in triangles {
        for (from, to, far) in [(a, b, c), (b, c, a), (c, a, b)] {
            let ends = [from.min(to), from.max(to)];
            let corners = corners_of_edge.entry(ends).or_insert_with(|| {
                ends_in_order.push(ends);
                Vec::with_capacity(2)
            });
            corners.push(far);
        }
    }
    let length_m = |[a, b]: [usize; 2]| positions_m[a].distance(positions_m[b]);
    ends_in_order
        .into_iter()
        .map(|ends| {
            let fold = match corners_of_edge[&ends][..] {
                [first, second, ..] => Some(Hinge {
                    corners: [first, second],
                    length_m: length_m([first, second]),
                    shortest_m: length_m([first, second]),
                }),
                _ => None,
            };
            Edge {
                ends,
                length_m: length_m(ends),
                shortest_m: length_m(ends),
                fold,
            }
        })
        .collect()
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

fn split(input: &WrinkleInput, edges: &[Edge]) -> Level {
    let first = input.positions_m.len();
    let mut finer = input.clone();
    let mut middles = HashMap::with_capacity(edges.len());
    for (index, edge) in edges.iter().enumerate() {
        let [a, b] = edge.ends;
        middles.insert(edge.ends, first + index);
        finer.positions_m.push(if edge.fold.is_some() {
            point_between(input, edge.ends)
        } else {
            input.positions_m[a].midpoint(input.positions_m[b])
        });
        let normal = (input.normals[a] + input.normals[b]).normalize_or_zero();
        finer.normals.push(normal);
        finer
            .weights
            .push(mix_weights(&input.weights[a], &input.weights[b]));
    }
    let middle_of = |a: usize, b: usize| middles[&[a.min(b), a.max(b)]];
    finer.triangles = input
        .triangles
        .iter()
        .flat_map(|&[a, b, c]| {
            let (ab, bc, ca) = (middle_of(a, b), middle_of(b, c), middle_of(c, a));
            [[a, ab, ca], [ab, b, bc], [ca, bc, c], [ab, bc, ca]]
        })
        .collect();
    let parents = edges.iter().map(|edge| edge.ends).collect();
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
    fn new(input: WrinkleInput, parents: Vec<[usize; 2]>) -> Self {
        let mut edges = find_edges(&input.triangles, &input.positions_m);
        // Relaxed one after another in the order of the mesh, the edges would push the cloth to one side.
        let mut random = Mt::new(3);
        for index in (1..edges.len()).rev() {
            edges.swap(index, random.next_u32() as usize % (index + 1));
        }
        let mut neighbor_counts = vec![0.0; input.positions_m.len()];
        for end in edges.iter().flat_map(|edge| edge.ends) {
            neighbor_counts[end] += 1.0;
        }
        let mean_edge_m =
            edges.iter().map(|edge| edge.length_m).sum::<f32>() / edges.len().max(1) as f32;
        Self {
            input,
            edges,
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
        let length_m = |[a, b]: [usize; 2]| points_m[a].distance(points_m[b]);
        for edge in &mut self.edges {
            edge.shortest_m = edge.shortest_m.min(length_m(edge.ends));
            if let Some(fold) = &mut edge.fold {
                fold.shortest_m = fold.shortest_m.min(length_m(fold.corners));
            }
        }
    }

    fn relax(
        &self,
        points_m: &mut [Vec3],
        skinned: &Skinned,
        settings: &WrinkleSettings,
        steps: usize,
    ) {
        const STRETCHED_FOLD_STIFFNESS: f32 = 0.2;
        // Bending gets stiffer with a finer mesh, so that the folds stay as wide.
        let stiffness = settings.bending / (settings.bending + self.mean_edge_m.powi(4));
        for _ in 0..steps {
            for edge in &self.edges {
                let shortest_m = edge.shortest_m * settings.slack;
                pull_together(points_m, edge.ends, |length_m| {
                    if length_m > edge.length_m {
                        length_m - edge.length_m
                    } else {
                        (length_m - shortest_m).min(0.0)
                    }
                });
            }
            for fold in self.edges.iter().filter_map(|edge| edge.fold) {
                let shortest_m = fold.shortest_m * settings.slack;
                pull_together(points_m, fold.corners, |length_m| {
                    let excess_m = if length_m > fold.length_m {
                        STRETCHED_FOLD_STIFFNESS * (length_m - fold.length_m)
                    } else {
                        (length_m - shortest_m).min(0.0)
                    };
                    stiffness * excess_m
                });
            }
            let places = skinned.positions_m.iter().zip(&skinned.normals);
            for (point, (&place, &normal)) in points_m.iter_mut().zip(places) {
                *point = hold(*point, place, normal, settings);
            }
        }
    }

    fn average_neighbors<T>(&self, values: &mut Vec<T>)
    where
        T: Copy + Default + std::ops::AddAssign + std::ops::Div<f32, Output = T>,
    {
        let mut sums = vec![T::default(); values.len()];
        for edge in &self.edges {
            let [a, b] = edge.ends;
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
    fn smooth_squashed_cloth(&self, normals: &mut [Vec3], skinned: &Skinned) {
        const ROUNDS: usize = 60;
        const SQUASHED: f32 = 0.45;
        const FREE: f32 = 0.8;
        let areas_m2 = self.areas_around(&skinned.positions_m);
        let rest_areas_m2 = self.areas_around(&self.input.positions_m);
        let mut means = normals.to_vec();
        for _ in 0..ROUNDS {
            self.average_neighbors(&mut means);
            means
                .iter_mut()
                .for_each(|mean| *mean = mean.normalize_or_zero());
        }
        let shares = areas_m2.iter().zip(&rest_areas_m2);
        for ((normal, mean), (area_m2, rest_m2)) in normals.iter_mut().zip(means).zip(shares) {
            let share = smoothstep(SQUASHED, FREE, area_m2 / (rest_m2 + 1e-12));
            *normal = mean.lerp(*normal, share).normalize_or_zero();
        }
    }

    fn measure_folds(&self, points_m: &[Vec3], skinned: &Skinned) -> Folds {
        const DEPTH_ROUNDS: usize = 12;
        let mut normals = find_normals(&self.input.triangles, points_m);
        self.smooth_squashed_cloth(&mut normals, skinned);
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

/// Moves both points toward each other by the part of the way between them that `excess_of` its length is.
fn pull_together(points_m: &mut [Vec3], [a, b]: [usize; 2], excess_of: impl Fn(f32) -> f32) {
    let between = points_m[b] - points_m[a];
    let length_m = between.length();
    if length_m > 1e-9 {
        let step = between * (0.5 * excess_of(length_m) / length_m);
        points_m[a] += step;
        points_m[b] -= step;
    }
}

/// Pulls a point back to its skinned place and keeps it near.
fn hold(point: Vec3, place: Vec3, normal: Vec3, settings: &WrinkleSettings) -> Vec3 {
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
        let edges = find_edges(&input.triangles, &input.positions_m);
        // Too coarse for any fold.
        let first = split(input, &edges);
        let split_again = |level: &Level| {
            let mut finer = split(&level.input, &level.edges);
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

    /// Each pose is solved from the folds of the one before it.
    pub fn solve_chain(&self, poses: &[Vec<JointMove>]) -> Vec<Folds> {
        let Some((first, others)) = poses.split_first() else {
            return Vec::new();
        };
        let finest = &self.finest;
        let mut random = Mt::new(3);
        let mut away_m = Vec::new();
        for level in &self.coarser {
            let skinned = level.skin(first);
            let points_m = self.fold(level, &skinned, &away_m, &mut random);
            let places = points_m.iter().zip(&skinned.positions_m);
            away_m = places.map(|(point, place)| point - place).collect();
        }
        let mut skinned = finest.skin(first);
        let mut points_m = self.fold(finest, &skinned, &away_m, &mut random);
        let mut solved = vec![finest.measure_folds(&points_m, &skinned)];
        for pose in others {
            let next = finest.skin(pose);
            for (index, point) in points_m.iter_mut().enumerate() {
                let away = skinned.turns[index].inverse() * (*point - skinned.positions_m[index]);
                *point = next.positions_m[index] + next.turns[index] * away;
            }
            finest.relax(
                &mut points_m,
                &next,
                &self.settings,
                self.settings.steps / 2,
            );
            solved.push(finest.measure_folds(&points_m, &next));
            skinned = next;
        }
        solved
    }

    /// `coarser_away_m`: how far the folds of the level before moved its points, none for the first one.
    fn fold(
        &self,
        level: &Level,
        skinned: &Skinned,
        coarser_away_m: &[Vec3],
        random: &mut Mt,
    ) -> Vec<Vec3> {
        /// Perfectly even cloth would only shrink.
        const UNEVENNESS: f32 = 0.3;
        let away = |point: usize| coarser_away_m.get(point).copied().unwrap_or_default();
        let between = level
            .parents
            .iter()
            .map(|&[a, b]| away(a).midpoint(away(b)));
        let old_count = skinned.positions_m.len() - level.parents.len();
        let away_m = (0..old_count).map(away).chain(between);
        let places = skinned.positions_m.iter().zip(&skinned.normals);
        let mut points_m: Vec<Vec3> = places
            .zip(away_m)
            .map(|((&place, &normal), away)| {
                let height = random.next_u32() as f32 / u32::MAX as f32 - 0.6;
                place + away + normal * (UNEVENNESS * level.mean_edge_m * height)
            })
            .collect();
        level.relax(&mut points_m, skinned, &self.settings, self.settings.steps);
        points_m
    }
}
