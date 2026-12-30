//! The simple collision of a mesh: a few convex hulls that stand no further from its surface than what is allowed. It is
//! cooked, because a contact with the triangles themselves costs ten times as much and more.
//!
//! Where a hull stands away from the surface there is a void: room that looks empty but blocks. It is looked for from the
//! surface up and from the hull down. The pieces with a void larger than allowed are cut in two until there is none, and
//! then neighbors are joined again while that stays so.

use std::cmp::Ordering;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::sync::LazyLock;

use parry3d_f64::bounding_volume::BoundingVolume;
use parry3d_f64::math::Vector;
use parry3d_f64::query::{PointQuery, PointQueryWithLocation, Ray, RayCast};
use parry3d_f64::shape::{ConvexPolyhedron, FeatureId, TriMesh};
use plana_asset::format::content_hash;
use plana_asset::mesh::MeshCollision;
use plana_core::math::Vec3;
use plana_core::uuid::Uuid;
use rayon::prelude::*;

use crate::cooking_cache::{CookingCache, locked_version};

/// The largest void, as a part of the longest side of the mesh.
const ALLOWED_VOID: f64 = 0.05;
/// What counts as the longest side of a smaller or a larger mesh.
const LONGEST_SIDE_M: [f64; 2] = [0.4, 2.0];
/// A void this many times larger than allowed is taken to get down to `MOST_HULLS`.
const LARGEST_EXCESS: f64 = 2.5;
const MOST_HULLS: usize = 16;
/// A mesh that needs more is a landscape or a building to walk through, and keeps its triangles.
const MOST_HULLS_OF_ALL: usize = 64;
/// Of all hulls together, but for `FEWEST_CORNERS` that each may have.
const MOST_CORNERS: usize = 128;
const FEWEST_CORNERS: usize = 32;
/// How far the surface that is measured may be off, as a part of the allowed void.
const ROUGHNESS: f64 = 0.1;
/// How far the corners that are left out may stand off, as a part of the longest side.
const SMALLEST_GAP: f64 = 0.01;
/// How far the corners of a box may stand off from the hull that it replaces, as a part of the longest side.
const LARGEST_BOX_GAP: f64 = 0.025;
/// How much larger that box may be. One around a cylinder is 1.27 times as large and would not roll.
const LARGEST_BOX_EXCESS: f64 = 1.1;
/// A flat thing gets this behind its face.
const THICKNESS_M: f64 = 0.01;
const FEWEST_SAMPLES: f64 = 1500.0;
/// A void between samples further apart would not be seen.
const LARGEST_STEP_M2: f64 = 1.0;
/// What is larger is taken for a landscape without a look.
const LARGEST_AREA_M2: f64 = 25_000.0;
/// A landscape is at least so long.
const LANDSCAPE_SIDE_M: f64 = 8.0;
const FEWEST_SAMPLES_OF_PART: f64 = 60.0;
const ROUGHNESS_THAT_CHOOSES: f64 = 0.5;
const CUTS_AT_SAMPLES: usize = 8;
const CUTS_ALONG_AXIS: u32 = 6;
const AXES: [Vector; 3] = [Vector::X, Vector::Y, Vector::Z];

type Triangle = [Vector; 3];

/// How closely a piece is looked at.
#[derive(Clone, Copy)]
struct Look {
    /// One sample in so many.
    every: usize,
    samples_of_hull: f64,
}

impl Look {
    const CLOSE: Self = Self {
        every: 1,
        samples_of_hull: 200.0,
    };

    /// To choose the plane of a cut.
    fn quick(samples: usize) -> Self {
        Self {
            every: samples.div_ceil(150).max(1),
            samples_of_hull: 25.0,
        }
    }
}

/// A point of the surface.
#[derive(Clone, Debug)]
struct Sample {
    position: Vector,
    normal: Vector,
    area_m2: f64,
    /// Along the normal to the next surface.
    free_m: f64,
    /// How far its hull stood off when `void_m` was found.
    gap_m: f64,
    void_m: f64,
}

#[derive(Clone, Copy, Debug)]
struct Plane {
    normal: Vector,
    distance: f64,
}

impl Plane {
    fn height(&self, point: Vector) -> f64 {
        self.normal.dot(point) - self.distance
    }
}

#[derive(Clone, Debug)]
struct Hull {
    shape: ConvexPolyhedron,
    faces: Vec<Plane>,
    volume_m3: f64,
    area_m2: f64,
}

/// A part of the surface with the hull around it.
#[derive(Clone, Debug)]
struct Piece {
    /// Empty once pieces are joined, for they are not cut again.
    triangles: Vec<Triangle>,
    samples: Vec<Sample>,
    hull: Hull,
    /// Between the surface and the hull, over all samples.
    void_m3: f64,
    /// The largest, but for a few samples: one in a crack says little.
    void_m: f64,
}

impl Hull {
    fn around(points: &[Vector]) -> Option<Self> {
        let shape = ConvexPolyhedron::from_convex_hull(points)?;
        let faces: Vec<Plane> = (shape.faces().iter())
            .map(|face| {
                let corner = shape.vertices_adj_to_face()[face.first_vertex_or_edge as usize];
                let distance = face.normal.dot(shape.points()[corner as usize]);
                Plane {
                    normal: face.normal,
                    distance,
                }
            })
            .collect();
        let (corners, triangles) = shape.to_trimesh();
        let from = corners[0];
        let parts = triangles.iter().map(|triangle| {
            let [a, b, c] = triangle.map(|corner| corners[corner as usize] - from);
            (a.dot(b.cross(c)) / 6.0, turned_area(&[a, b, c]).length())
        });
        let (volume_m3, area_m2) = parts.fold((0.0, 0.0), |whole, part| {
            (whole.0 + part.0, whole.1 + part.1)
        });
        Some(Self {
            shape,
            faces,
            volume_m3,
            area_m2,
        })
    }

    /// Of a flat surface, with some thickness behind it.
    fn of_surface(triangles: &[Triangle]) -> Option<Self> {
        let mut points = corners_of(triangles);
        let areas = || triangles.iter().map(turned_area);
        let area_m2: f64 = areas().map(Vector::length).sum();
        // Of a thin closed box it is half of the area times the thickness.
        let is_solid = |hull: &Self| hull.volume_m3 > area_m2 * THICKNESS_M * 0.05;
        if let Some(hull) = Self::around(&points).filter(is_solid) {
            return Some(hull);
        }
        let largest = areas().max_by(|a, b| a.length_squared().total_cmp(&b.length_squared()))?;
        let behind = -largest.try_normalize()? * THICKNESS_M;
        let moved: Vec<Vector> = points.iter().map(|point| point + behind).collect();
        points.extend(moved);
        Self::around(&points)
    }

    /// From a point in it to its surface.
    fn exit(&self, from: Vector, along: Vector) -> f64 {
        let ways = self.faces.iter().filter_map(|face| {
            let climb = face.normal.dot(along);
            (climb > 1e-9).then(|| (-face.height(from) / climb).max(0.0))
        });
        ways.fold(f64::MAX, f64::min)
    }

    fn holds(&self, other: &Self, tolerance_m: f64) -> bool {
        let is_in =
            |corner: &Vector| (self.faces.iter()).all(|face| face.height(*corner) <= tolerance_m);
        other.shape.points().iter().all(is_in)
    }

    /// The corners of a box around it that is nearly the same: contacts with a box cost least of all.
    fn as_box(&self, largest_gap_m: f64) -> Option<Vec<Vec3>> {
        let corners = self.shape.points();
        let boxes = [Some(AXES), self.axes_of_largest_faces()].into_iter();
        let boxes = boxes.flatten().map(|axes| {
            let reach = axes.map(|axis| {
                let along = corners.iter().map(|corner| corner.dot(axis));
                along.fold((f64::MAX, f64::MIN), |(low, high), at| {
                    (low.min(at), high.max(at))
                })
            });
            let volume_m3: f64 = reach.iter().map(|(low, high)| high - low).product();
            (volume_m3, axes, reach)
        });
        let (volume_m3, axes, reach) = boxes.min_by(|a, b| a.0.total_cmp(&b.0))?;
        if volume_m3 > self.volume_m3 * LARGEST_BOX_EXCESS {
            return None;
        }
        let corner = |number: usize| -> Vector {
            let sides = (0..3).map(|axis| {
                let (low, high) = reach[axis];
                axes[axis] * [low, high][number >> axis & 1]
            });
            sides.sum()
        };
        let corners: Vec<Vector> = (0..8).map(corner).collect();
        let is_near =
            |corner: &Vector| self.shape.distance_to_local_point(*corner, true) <= largest_gap_m;
        (corners.iter().all(is_near)).then(|| corners.iter().map(|it| it.as_vec3()).collect())
    }

    /// Of the largest face and of the largest one beside it.
    fn axes_of_largest_faces(&self) -> Option<[Vector; 3]> {
        let area_of = |face: usize| {
            let face = self.shape.faces()[face];
            let first = face.first_vertex_or_edge as usize;
            let around =
                &self.shape.vertices_adj_to_face()[first..][..face.num_vertices_or_edges as usize];
            let corner = |index: u32| self.shape.points()[index as usize];
            let parts = (around.windows(2))
                .map(|side| turned_area(&[corner(around[0]), corner(side[0]), corner(side[1])]));
            parts.sum::<Vector>().length()
        };
        let mut faces: Vec<(f64, Vector)> = (self.faces.iter().enumerate())
            .map(|(index, face)| (area_of(index), face.normal))
            .collect();
        faces.sort_by(|a, b| b.0.total_cmp(&a.0));
        let (_, first) = *faces.first()?;
        let beside = faces
            .iter()
            .find(|(_, normal)| normal.dot(first).abs() < 0.3);
        let (_, beside) = beside?;
        let second = (beside - first * beside.dot(first)).try_normalize()?;
        Some([first, second, first.cross(second)])
    }

    /// Without the corners that matter least: contacts cost time for every one.
    fn with_few_corners(&self, most: usize, smallest_gap_m: f64) -> Vec<Vec3> {
        let corners = self.shape.points();
        let height = |corner: usize, up: Vector| corners[corner].dot(up);
        let farthest = |up: Vector| {
            (0..corners.len()).max_by(|&a, &b| height(a, up).total_cmp(&height(b, up)))
        };
        let size = self.shape.local_aabb().extents();
        let sides = [-1.0, 1.0];
        let edges = (sides.iter()).flat_map(|x| sides.iter().map(move |y| (x, y)));
        let to_corners =
            edges.flat_map(|(x, y)| sides.iter().map(move |z| Vector::new(*x, *y, *z) / size));
        // From the corners toward the sides and corners of its box on, each round adds those farthest outside.
        let mut kept: BTreeSet<usize> = (AXES.into_iter().chain(AXES.map(|axis| -axis)))
            .chain(to_corners)
            .filter_map(farthest)
            .collect();
        loop {
            let points: Vec<Vector> = kept.iter().map(|&corner| corners[corner]).collect();
            let Some(hull) = Self::around(&points) else {
                return corners.iter().map(|corner| corner.as_vec3()).collect();
            };
            let mut outside: Vec<(f64, usize)> = (hull.faces.iter())
                .filter_map(|face| {
                    let corner = farthest(face.normal)?;
                    Some((face.height(corners[corner]), corner))
                })
                .filter(|(gap, corner)| *gap > smallest_gap_m && !kept.contains(corner))
                .collect();
            let room = most.saturating_sub(kept.len());
            if outside.is_empty() || room == 0 {
                return points.iter().map(|corner| corner.as_vec3()).collect();
            }
            outside.sort_by(|a, b| b.0.total_cmp(&a.0).then(a.1.cmp(&b.1)));
            let added = outside.iter().map(|&(_, corner)| corner);
            kept.extend(added.take(room.min(most / 8)));
        }
    }
}

/// Along the normal, with the area as its length.
fn turned_area([a, b, c]: &Triangle) -> Vector {
    (b - a).cross(c - a) * 0.5
}

/// Points with the normals there, one for each `step_m2`.
fn spread_over(triangles: &[Triangle], step_m2: f64) -> impl Iterator<Item = (Vector, Vector)> {
    let mut left_m2 = step_m2 * 0.5;
    let mut number = 0.0;
    triangles.iter().flat_map(move |triangle @ [a, b, c]| {
        let area = turned_area(triangle);
        let normal = area.normalize_or_zero();
        left_m2 += area.length();
        let count = (left_m2 / step_m2).floor();
        left_m2 -= count * step_m2;
        let first = number;
        number += count;
        (1..=count as u32).map(move |point| {
            // Of Roberts' R2 sequence, folded into the triangle.
            let number = first + f64::from(point);
            let [mut x, mut y] = [0.754_877_666, 0.569_840_291].map(|it| (number * it).fract());
            if x + y > 1.0 {
                (x, y) = (1.0 - x, 1.0 - y);
            }
            (a + (b - a) * x + (c - a) * y, normal)
        })
    })
}

fn corners_of(triangles: &[Triangle]) -> Vec<Vector> {
    let mut known = BTreeSet::new();
    let corners = triangles.iter().flatten().copied();
    corners
        .filter(|corner| known.insert(corner.to_array().map(f64::to_bits)))
        .collect()
}

/// With one corner in each cell of a grid.
fn roughened(triangles: &[Triangle], cell_m: f64) -> Vec<Triangle> {
    let cell_of = |corner: Vector| (corner / cell_m).floor().to_array().map(|cell| cell as i64);
    let mut cells = HashMap::new();
    let mut known = HashSet::new();
    let mut rough = Vec::new();
    for triangle in triangles {
        let of = triangle.map(cell_of);
        let corners =
            [0, 1, 2].map(|corner| *(cells.entry(of[corner])).or_insert(triangle[corner]));
        let has_area = of[0] != of[1] && of[1] != of[2] && of[0] != of[2];
        if has_area && known.insert(of) {
            rough.push(corners);
        }
    }
    rough
}

/// The part above the plane and the part below it.
fn cut_triangles(triangles: &[Triangle], plane: &Plane) -> [Vec<Triangle>; 2] {
    const ON_PLANE_M: f64 = 1e-7;
    let [mut above, mut below] = [Vec::new(), Vec::new()];
    for triangle in triangles {
        let heights = triangle.map(|corner| plane.height(corner));
        if heights.iter().all(|&height| height <= ON_PLANE_M) {
            below.push(*triangle);
            continue;
        }
        if heights.iter().all(|&height| height >= -ON_PLANE_M) {
            above.push(*triangle);
            continue;
        }
        for (side, way) in [(&mut above, 1.0), (&mut below, -1.0)] {
            let mut kept = Vec::with_capacity(4);
            for from in 0..3 {
                let to = (from + 1) % 3;
                let (height, next) = (heights[from] * way, heights[to] * way);
                if height >= 0.0 {
                    kept.push(triangle[from]);
                }
                if height * next < 0.0 {
                    let share = height / (height - next);
                    kept.push(triangle[from].lerp(triangle[to], share));
                }
            }
            side.extend((2..kept.len()).map(|last| [kept[0], kept[last - 1], kept[last]]));
        }
    }
    [above, below]
}

/// Which piece of the surface each corner hangs together with.
fn connected_parts(count: usize, triangles: &[[u32; 3]]) -> Vec<Vec<[u32; 3]>> {
    fn root_of(above: &mut [usize], mut corner: usize) -> usize {
        while above[corner] != corner {
            above[corner] = above[above[corner]];
            corner = above[corner];
        }
        corner
    }
    let mut above: Vec<usize> = (0..count).collect();
    for triangle in triangles {
        let [a, b, c] = triangle.map(|corner| corner as usize);
        for other in [b, c] {
            let (root, other) = (root_of(&mut above, a), root_of(&mut above, other));
            above[other] = root;
        }
    }
    let mut parts: BTreeMap<usize, Vec<[u32; 3]>> = BTreeMap::new();
    for triangle in triangles {
        let root = root_of(&mut above, triangle[0] as usize);
        parts.entry(root).or_default().push(*triangle);
    }
    parts.into_values().collect()
}

/// Joins the corners in each cell of a grid.
fn cluster(corners: &[Vec3], indices: &[u32], cell_m: f64) -> (Vec<Vector>, Vec<[u32; 3]>) {
    let mut cells = HashMap::new();
    let mut kept = Vec::new();
    let mut cell_of = |corner: &Vec3| {
        let corner = corner.as_dvec3();
        let cell = (corner / cell_m).floor().to_array().map(|cell| cell as i64);
        *cells.entry(cell).or_insert_with(|| {
            kept.push(corner);
            kept.len() as u32 - 1
        })
    };
    let cell_of: Vec<u32> = corners.iter().map(&mut cell_of).collect();
    let triangles = (indices.as_chunks::<3>().0.iter())
        .map(|triangle| triangle.map(|corner| cell_of[corner as usize]))
        .filter(|[a, b, c]| a != b && b != c && a != c)
        .collect();
    (kept, triangles)
}

struct Cutter {
    surface: TriMesh,
    allowed_m: f64,
}

impl Cutter {
    /// How large the ball is that fits between the surface at the sample and the hull, about.
    fn measure(&self, sample: &mut Sample, hull: &Hull) {
        let gap_m = hull.exit(sample.position, sample.normal).min(sample.free_m);
        if gap_m == sample.gap_m {
            return;
        }
        sample.gap_m = gap_m;
        // No smaller void decides anything.
        if gap_m < self.allowed_m * 0.1 {
            sample.void_m = 0.0;
            return;
        }
        let middle = sample.position + sample.normal * (gap_m * 0.5);
        let nearest = self.surface.project_local_point(middle, false).point;
        sample.void_m = (2.0 * nearest.distance(middle)).min(gap_m);
        if sample.void_m > self.allowed_m && self.is_inside_shell(middle) {
            sample.void_m = 0.0;
        }
    }

    /// Whether the point sees the backs of faces on one side, as in a barrel that was made without a bottom because it
    /// stands on the ground.
    fn is_inside_shell(&self, point: Vector) -> bool {
        let sides = [-1.0, 1.0];
        let corners = sides.map(|x| sides.map(|y| sides.map(|z| Vector::new(x, y, z).normalize())));
        let corners = corners.into_iter().flatten().flatten();
        let ways = corners.chain(AXES).chain(AXES.map(|axis| -axis));
        let backs = ways.filter(|way| self.look(point, *way).is_some_and(|(_, is_back)| is_back));
        backs.count() >= 4
    }

    /// How far it is to the next face, and whether that shows its back.
    fn look(&self, from: Vector, along: Vector) -> Option<(f64, bool)> {
        let ray = Ray::new(from, along);
        let hit = self
            .surface
            .cast_local_ray_and_get_normal(&ray, f64::MAX, false)?;
        // A triangle names its front 0 and its back 1.
        let is_back = hit.feature == FeatureId::Face(1);
        Some((hit.time_of_impact, is_back))
    }

    /// How far the hull stands off above the surface, evenly over the hull, the farthest first. A ring gets a lid that
    /// its own samples do not see.
    fn heights_of_hull(&self, hull: &Hull, count: f64) -> Vec<f64> {
        let (corners, triangles) = hull.shape.to_trimesh();
        let triangles: Vec<Triangle> = (triangles.iter())
            .map(|triangle| triangle.map(|corner| corners[corner as usize]))
            .collect();
        let mut heights: Vec<f64> = spread_over(&triangles, hull.area_m2 / count)
            .map(|(point, _)| {
                let (nearest, (triangle, _)) =
                    (self.surface).project_local_point_and_get_location(point, false);
                let above = point - nearest.point;
                let normal = self.surface.triangle(triangle).normal();
                let is_above = normal.is_some_and(|normal| normal.dot(above) > 0.0);
                let height_m = if is_above { above.length() } else { 0.0 };
                if height_m > self.allowed_m && self.is_inside_shell(point) {
                    0.0
                } else {
                    height_m
                }
            })
            .collect();
        heights.sort_by(|a, b| b.total_cmp(a));
        heights
    }

    fn piece(
        &self,
        triangles: Vec<Triangle>,
        mut samples: Vec<Sample>,
        hull: Hull,
        look: Look,
    ) -> Piece {
        for sample in &mut samples {
            self.measure(sample, &hull);
        }
        samples.sort_by(|a, b| b.void_m.total_cmp(&a.void_m));
        let few = (samples.len() / 100).min(3);
        let of_samples = samples.get(few).map_or(0.0, |sample| sample.void_m);
        let heights = self.heights_of_hull(&hull, look.samples_of_hull);
        let few = (heights.len() / 100).min(3);
        let of_hull = heights.get(few).copied().unwrap_or_default();
        let below_hull_m3 = heights.iter().sum::<f64>() * hull.area_m2 / look.samples_of_hull;
        let on_surface_m3: f64 = samples.iter().map(|it| it.void_m * it.area_m2).sum();
        Piece {
            void_m3: on_surface_m3 * look.every as f64 + below_hull_m3,
            void_m: of_samples.max(of_hull),
            triangles,
            samples,
            hull,
        }
    }

    fn samples_on(&self, triangles: &[Triangle], step_m2: f64) -> Vec<Sample> {
        const JUST_ABOVE_M: f64 = 1e-4;
        let samples = spread_over(triangles, step_m2).map(|(position, normal)| {
            let next = self.look(position + normal * JUST_ABOVE_M, normal);
            let free_m = match next {
                Some((distance_m, false)) => distance_m + JUST_ABOVE_M,
                // It is inside something, where nobody sees it.
                Some((_, true)) => 0.0,
                None => f64::MAX,
            };
            Sample {
                position,
                normal,
                area_m2: step_m2,
                free_m,
                gap_m: -1.0,
                void_m: 0.0,
            }
        });
        samples.collect()
    }

    fn cut(
        &self,
        piece: &Piece,
        triangles: &[Triangle],
        plane: &Plane,
        look: Look,
    ) -> Option<[Piece; 2]> {
        let [above, below] = cut_triangles(triangles, plane);
        let hulls = [Hull::of_surface(&above)?, Hull::of_surface(&below)?];
        let samples = piece.samples.iter().step_by(look.every).cloned();
        let (over, under): (Vec<_>, Vec<_>) =
            samples.partition(|it| plane.height(it.position - it.normal * 1e-4) > 0.0);
        let [first, second] = hulls;
        Some([
            self.piece(above, over, first, look),
            self.piece(below, under, second, look),
        ])
    }

    /// Along the surface where it is worst, and across the piece.
    fn planes_for(piece: &Piece) -> Vec<Plane> {
        let mut planes: Vec<Plane> = Vec::new();
        for sample in piece.samples.iter().take(200) {
            let nearly = |axis: &Vector| sample.normal.dot(*axis).abs() > 0.985;
            let normal = match AXES.into_iter().find(nearly) {
                Some(axis) => axis * sample.normal.dot(axis).signum(),
                None => sample.normal,
            };
            let distance = normal.dot(sample.position);
            let is_like = |other: &Plane| {
                let alike = other.normal.dot(normal);
                let apart = other.distance * alike.signum() - distance;
                alike.abs() > 0.95 && apart.abs() < 0.02
            };
            if !planes.iter().any(is_like) {
                planes.push(Plane { normal, distance });
            }
            if planes.len() == CUTS_AT_SAMPLES {
                break;
            }
        }
        let bounds = piece.hull.shape.local_aabb();
        for normal in AXES {
            let (low, high) = (bounds.mins.dot(normal), bounds.maxs.dot(normal));
            planes.extend((1..CUTS_ALONG_AXIS).map(|step| Plane {
                normal,
                distance: low + (high - low) * f64::from(step) / f64::from(CUTS_ALONG_AXIS),
            }));
        }
        planes
    }

    fn cut_best(&self, piece: &Piece) -> Option<[Piece; 2]> {
        let look = Look::quick(piece.samples.len());
        let rough = roughened(&piece.triangles, self.allowed_m * ROUGHNESS_THAT_CHOOSES);
        let planes = Self::planes_for(piece);
        let costs: Vec<Option<f64>> = (planes.par_iter())
            .map(|plane| {
                let halves = self.cut(piece, &rough, plane, look)?;
                let cost = |half: &Piece| half.void_m3 + half.hull.volume_m3 * 0.5;
                Some(halves.iter().map(cost).sum())
            })
            .collect();
        let costs = planes.iter().zip(costs);
        let usable = costs.filter_map(|(plane, cost)| Some((plane, cost?)));
        let (best, _) = usable.min_by(|a, b| a.1.total_cmp(&b.1))?;
        self.cut(piece, &piece.triangles, best, Look::CLOSE)
    }

    fn join(&self, a: &Piece, b: &Piece) -> Option<Joined> {
        let is_near = |a: &Hull, b: &Hull| {
            let bounds = a.shape.local_aabb().loosened(self.allowed_m);
            bounds.intersects(&b.shape.local_aabb())
        };
        if !is_near(&a.hull, &b.hull) {
            return None;
        }
        let corners = [a, b].map(|piece| piece.hull.shape.points()).concat();
        let samples = [&a.samples[..], &b.samples[..]].concat();
        let piece = self.piece(Vec::new(), samples, Hull::around(&corners)?, Look::CLOSE);
        // What no sample sees, such as the room between two things.
        let grown_m3 = piece.hull.volume_m3 - a.hull.volume_m3 - b.hull.volume_m3;
        let grown_m = grown_m3.max(0.0) / piece.hull.volume_m3.powf(2.0 / 3.0);
        Some(Joined {
            cost_m: piece.void_m.max(grown_m),
            piece,
        })
    }

    /// `None` when that takes more pieces than there may be.
    fn cut_all(&self, mut pieces: Vec<Piece>) -> Option<Vec<Piece>> {
        const MOST_PIECES: usize = 4 * MOST_HULLS_OF_ALL;
        let mut done = Vec::new();
        loop {
            if pieces.len() + done.len() > MOST_PIECES {
                return None;
            }
            // Each is cut by itself, so all that are too large go at once.
            let (good, large): (Vec<_>, Vec<_>) =
                (pieces.into_iter()).partition(|piece| piece.void_m <= self.allowed_m);
            done.extend(good);
            if large.is_empty() {
                return Some(done);
            }
            let halves: Vec<Vec<Piece>> = (large.into_par_iter())
                .map(|piece| match self.cut_best(&piece) {
                    Some(halves) => halves.into(),
                    None => vec![Piece {
                        void_m: 0.0,
                        ..piece
                    }],
                })
                .collect();
            pieces = halves.into_iter().flatten().collect();
        }
    }

    /// `None` when too many are left.
    fn join_all(&self, pieces: Vec<Piece>) -> Option<Vec<Piece>> {
        let mut left = pieces.len();
        let mut pieces: Vec<Option<Piece>> = pieces.into_iter().map(Some).collect();
        let mut pairs: BTreeMap<[usize; 2], Joined> = BTreeMap::new();
        let mut first_new = 0;
        loop {
            let news = (first_new..pieces.len()).flat_map(|b| (0..b).map(move |a| [a, b]));
            let news: Vec<_> = news.collect();
            let news = news.into_par_iter().filter_map(|pair| {
                let [a, b] = pair.map(|index| pieces[index].as_ref());
                Some((pair, self.join(a?, b?)?))
            });
            pairs.par_extend(news);
            first_new = pieces.len();
            let by_cost = |a: &(_, &Joined), b: &(_, &Joined)| -> Ordering {
                a.1.cost_m.total_cmp(&b.1.cost_m)
            };
            let best = pairs.iter().min_by(by_cost);
            let most_m = if left > MOST_HULLS {
                self.allowed_m * LARGEST_EXCESS
            } else {
                self.allowed_m
            };
            let best = best.filter(|(_, joined)| joined.cost_m <= most_m);
            let Some((&pair, _)) = best else {
                break;
            };
            let joined = pairs.remove(&pair)?;
            pairs.retain(|other, _| !other.iter().any(|index| pair.contains(index)));
            for index in pair {
                pieces[index] = None;
            }
            pieces.push(Some(joined.piece));
            left -= 1;
        }
        (left <= MOST_HULLS_OF_ALL).then(|| pieces.into_iter().flatten().collect())
    }
}

/// The inner wall of a barrel has pieces of its own although the whole barrel is solid.
fn without_buried(mut pieces: Vec<Piece>, tolerance_m: f64) -> Vec<Piece> {
    let mut index = 0;
    while index < pieces.len() {
        let hull = &pieces[index].hull;
        let mut others = pieces
            .iter()
            .enumerate()
            .filter(|(other, _)| *other != index);
        if others.any(|(_, other)| other.hull.holds(hull, tolerance_m)) {
            pieces.remove(index);
        } else {
            index += 1;
        }
    }
    pieces
}

struct Joined {
    piece: Piece,
    cost_m: f64,
}

fn is_larger_than(size_m: f64) -> impl Fn(&Vec<Triangle>) -> bool {
    move |triangles| {
        let mut corners = triangles.iter().flatten();
        let first = corners.next().copied().unwrap_or_default();
        let (low, high) = corners.fold((first, first), |(low, high), corner| {
            (low.min(*corner), high.max(*corner))
        });
        low.distance(high) > size_m
    }
}

/// Whether it is walked on everywhere and seen from below nowhere.
fn is_landscape(triangles: &[Triangle], longest_side_m: f64) -> bool {
    let (mut all, mut up, mut down) = (0.0, 0.0, 0.0);
    for triangle in triangles {
        let area = turned_area(triangle);
        all += area.length();
        up += area.y.max(0.0);
        down -= area.y.min(0.0);
    }
    longest_side_m > LANDSCAPE_SIDE_M && up > 0.5 * all && down < 0.01 * all
}

/// `None` for a landscape that is not flat, and when that takes too many hulls.
fn divide(corners: &[Vec3], indices: &[u32], longest_side_m: f64) -> Option<Vec<Vec<Vec3>>> {
    let [least_m, most_m] = LONGEST_SIDE_M;
    let allowed_m = longest_side_m.clamp(least_m, most_m) * ALLOWED_VOID;
    let (corners, triangles) = cluster(corners, indices, allowed_m * ROUGHNESS);
    let parts = connected_parts(corners.len(), &triangles).into_iter();
    let with_corners = |part: Vec<[u32; 3]>| -> Vec<Triangle> {
        let corners = |triangle: [u32; 3]| triangle.map(|corner| corners[corner as usize]);
        part.into_iter().map(corners).collect()
    };
    let parts = parts.map(with_corners);
    let parts: Vec<Vec<Triangle>> = parts.filter(is_larger_than(allowed_m)).collect();
    let cutter = Cutter {
        surface: TriMesh::new(corners.clone(), triangles).ok()?,
        allowed_m,
    };
    let area_of = |part: &[Triangle]| -> f64 {
        part.iter()
            .map(|triangle| turned_area(triangle).length())
            .sum()
    };
    let area_m2: f64 = parts.iter().map(|part| area_of(part)).sum();
    if area_m2 > LARGEST_AREA_M2 {
        return None;
    }
    let step_m2 = (area_m2 / FEWEST_SAMPLES).min(LARGEST_STEP_M2);
    let is_landscape = is_landscape(&parts.concat(), longest_side_m);
    let pieces = parts.into_par_iter().filter_map(|part| {
        let step_m2 = step_m2.min(area_of(&part) / FEWEST_SAMPLES_OF_PART);
        let samples = cutter.samples_on(&part, step_m2);
        let hull = Hull::of_surface(&part)?;
        Some(cutter.piece(part, samples, hull, Look::CLOSE))
    });
    let pieces: Vec<Piece> = pieces.collect();
    if is_landscape && pieces.iter().any(|piece| piece.void_m > allowed_m) {
        return None;
    }
    let side_m = allowed_m / ALLOWED_VOID;
    let pieces = cutter.join_all(cutter.cut_all(pieces)?)?;
    let pieces = without_buried(pieces, side_m * SMALLEST_GAP);
    let most_corners = (MOST_CORNERS / pieces.len().max(1)).max(FEWEST_CORNERS);
    let hulls = pieces.iter().map(|piece| {
        let as_box = piece.hull.as_box(side_m * LARGEST_BOX_GAP);
        as_box.unwrap_or_else(|| (piece.hull).with_few_corners(most_corners, side_m * SMALLEST_GAP))
    });
    Some(hulls.collect())
}

/// Around all the triangles. `None` for a flat mesh.
fn whole_hull(corners: &[Vec3], indices: &[u32]) -> Option<Hull> {
    let used: BTreeSet<u32> = indices.iter().copied().collect();
    let points = used
        .iter()
        .map(|&corner| corners[corner as usize].as_dvec3());
    Hull::around(&points.collect::<Vec<_>>())
}

fn longest_side_m(hull: &Hull) -> f64 {
    hull.shape.local_aabb().extents().max_element()
}

/// Names everything that goes into the collision.
fn hash_input(corners: &[Vec3], indices: &[u32]) -> Uuid {
    static METHOD: LazyLock<String> = LazyLock::new(|| {
        let this_file = content_hash(include_bytes!("collision.rs"));
        format!("{this_file} {}", locked_version("parry3d-f64"))
    });
    let corners: Vec<[f32; 3]> = corners.iter().map(Vec3::to_array).collect();
    let corners = content_hash(bytemuck::cast_slice(&corners));
    let indices = content_hash(bytemuck::cast_slice(indices));
    content_hash(format!("{} {corners} {indices}", *METHOD).as_bytes())
}

/// Whether it needs triangles, then of each hull the number of its corners and the corners.
fn to_bytes(collision: &MeshCollision) -> Vec<u8> {
    let mut words = vec![u32::from(collision.needs_triangles)];
    for hull in &collision.hulls {
        words.push(hull.len() as u32);
        words.extend(hull.iter().flat_map(Vec3::to_array).map(f32::to_bits));
    }
    bytemuck::cast_slice(&words).to_vec()
}

fn from_bytes(bytes: &[u8]) -> Option<MeshCollision> {
    let words: Vec<u32> = bytemuck::pod_collect_to_vec(bytes);
    let (needs_triangles, mut rest) = words.split_first()?;
    let mut hulls = Vec::new();
    while let Some((count, after)) = rest.split_first() {
        let (hull, others) = after.split_at_checked(*count as usize * 3)?;
        let corner = |corner: &[u32; 3]| Vec3::from(corner.map(f32::from_bits));
        hulls.push(hull.as_chunks().0.iter().map(corner).collect());
        rest = others;
    }
    Some(MeshCollision {
        hulls,
        needs_triangles: *needs_triangles != 0,
    })
}

/// Three indices per triangle. Taken from the cache when it has it.
pub fn simple_collision(
    corners: &[Vec3],
    indices: &[u32],
    cache: Option<&CookingCache>,
) -> MeshCollision {
    let input = hash_input(corners, indices);
    let known = cache.and_then(|cache| cache.find(input));
    if let Some(known) = known.and_then(|bytes| from_bytes(&bytes)) {
        return known;
    }
    let collision = simplify(corners, indices);
    if let Some(Err(error)) = cache.map(|cache| cache.keep(input, &to_bytes(&collision))) {
        log::warn!("The next cooking makes this collision again: {error}");
    }
    collision
}

fn simplify(corners: &[Vec3], indices: &[u32]) -> MeshCollision {
    let whole = whole_hull(corners, indices);
    let longest_side_m = whole.as_ref().map_or(0.0, longest_side_m);
    match divide(corners, indices, longest_side_m) {
        Some(hulls) if !hulls.is_empty() => MeshCollision {
            hulls,
            needs_triangles: false,
        },
        _ => unsimplified_collision(corners, indices),
    }
}

/// For a mesh that is not simplified.
pub fn unsimplified_collision(corners: &[Vec3], indices: &[u32]) -> MeshCollision {
    let few_corners = |hull: &Hull| {
        let smallest_gap_m = longest_side_m(hull) * SMALLEST_GAP;
        hull.with_few_corners(MOST_CORNERS, smallest_gap_m)
    };
    MeshCollision {
        hulls: whole_hull(corners, indices)
            .iter()
            .map(few_corners)
            .collect(),
        needs_triangles: true,
    }
}
