//! Two shapes measured against each other on the triangles that are drawn, with a grid of rays along each axis.

use plana_core::math::{DVec2, DVec3};

use crate::entity_bounds::Bounds;

/// Smaller gaps and overlaps are how things normally stand on and against each other.
pub const TOLERANCE_M: f64 = 0.02;
const RAYS_PER_SIDE: usize = 64;
/// Off the middle, where the edges of symmetric meshes are.
const RAY_OFFSET: [f64; 2] = [0.437, 0.561];
/// Fewer rays than this are where a ray ran along an edge.
const LEAST_OVERLAPPING_RAYS: usize = 4;
const MOST_LOWEST_POINTS: usize = 256;

/// The front has its corners counterclockwise.
pub type Triangle = [DVec3; 3];

pub fn inflate(bounds: &Bounds) -> Bounds {
    let margin = DVec3::splat(TOLERANCE_M);
    Bounds {
        min: bounds.min - margin,
        max: bounds.max + margin,
    }
}
pub fn overlap_along(a: &Bounds, b: &Bounds, axis: usize) -> bool {
    a.min[axis] < b.max[axis] && b.min[axis] < a.max[axis]
}
pub fn overlap(a: &Bounds, b: &Bounds) -> bool {
    (0..3).all(|axis| overlap_along(a, b, axis))
}
fn bounds_of([a, b, c]: &Triangle) -> Bounds {
    Bounds {
        min: a.min(*b).min(*c),
        max: a.max(*b).max(*c),
    }
}
/// Whether a ray along any axis through the area can meet the triangle.
pub fn crosses_rays_of(area: &Bounds, triangle: &Triangle) -> bool {
    let around = bounds_of(triangle);
    (0..3)
        .filter(|&axis| overlap_along(&around, area, axis))
        .count()
        >= 2
}

/// Rays along one axis through an area.
struct RayGrid<'a> {
    axis: usize,
    /// Right-handed with `axis`, so that the sign of a projected area tells which side of a triangle the ray meets.
    sides: [usize; 2],
    area: &'a Bounds,
}

impl<'a> RayGrid<'a> {
    fn new(axis: usize, area: &'a Bounds) -> Self {
        Self {
            axis,
            sides: [(axis + 1) % 3, (axis + 2) % 3],
            area,
        }
    }
    fn step_m(&self, side: usize) -> f64 {
        (self.area.max[side] - self.area.min[side]) / RAYS_PER_SIDE as f64
    }
    fn ray(&self, u: usize, v: usize) -> DVec2 {
        let place = |ray: usize, which: usize| {
            let side = self.sides[which];
            self.area.min[side] + (ray as f64 + RAY_OFFSET[which]) * self.step_m(side)
        };
        DVec2::new(place(u, 0), place(v, 1))
    }
    /// The rays that can be inside the bounds.
    fn rays_within(&self, side: usize, bounds: &Bounds) -> std::ops::RangeInclusive<usize> {
        let to_ray = |position: f64| {
            let ray = (position - self.area.min[side]) / self.step_m(side);
            ray.clamp(0.0, (RAYS_PER_SIDE - 1) as f64) as usize
        };
        to_ray(bounds.min[side])..=to_ray(bounds.max[side])
    }

    /// What each ray meets. `needed` tells the rays that matter.
    fn shoot(&self, triangles: &[Triangle], needed: impl Fn(usize) -> bool) -> Vec<RayContents> {
        let mut hits = vec![Vec::new(); RAYS_PER_SIDE * RAYS_PER_SIDE];
        let [side_u, side_v] = self.sides;
        for triangle in triangles {
            let bounds = bounds_of(triangle);
            if !self
                .sides
                .iter()
                .all(|&side| overlap_along(&bounds, self.area, side))
            {
                continue;
            }
            let projected = ProjectedTriangle::new(triangle, self);
            for v in self.rays_within(side_v, &bounds) {
                for u in self.rays_within(side_u, &bounds) {
                    let ray = v * RAYS_PER_SIDE + u;
                    if needed(ray)
                        && let Some(distance_m) = projected.distance_at(self.ray(u, v))
                    {
                        // The normal of a front points against the ray.
                        let enters = projected.area < 0.0;
                        hits[ray].push(Hit { distance_m, enters });
                    }
                }
            }
        }
        hits.into_iter().map(RayContents::from_hits).collect()
    }
}

#[derive(Clone, Copy)]
struct Hit {
    distance_m: f64,
    /// Whether the ray goes into the solid there or comes out of it.
    enters: bool,
}

struct Interval {
    begin_m: f64,
    end_m: f64,
}

impl Interval {
    fn contains(&self, distance_m: f64) -> bool {
        distance_m > self.begin_m && distance_m < self.end_m
    }
}

/// What one ray meets of one thing.
#[derive(Default)]
struct RayContents {
    solids: Vec<Interval>,
    /// They belong to no closed solid, such as a floor that is a single plane.
    surfaces: Vec<Hit>,
}

impl RayContents {
    fn from_hits(mut hits: Vec<Hit>) -> Self {
        hits.sort_by(|a, b| {
            let by_distance = a.distance_m.total_cmp(&b.distance_m);
            by_distance.then(b.enters.cmp(&a.enters))
        });
        let mut contents = Self::default();
        let mut open = Vec::new();
        for hit in hits {
            if hit.enters {
                open.push(hit);
            } else if let Some(entered) = open.pop() {
                if open.is_empty() {
                    contents.solids.push(Interval {
                        begin_m: entered.distance_m,
                        end_m: hit.distance_m,
                    });
                }
            } else {
                contents.surfaces.push(hit);
            }
        }
        contents.surfaces.append(&mut open);
        contents
    }
    fn is_empty(&self) -> bool {
        self.solids.is_empty() && self.surfaces.is_empty()
    }
    fn distances_m(&self) -> impl Iterator<Item = f64> {
        let ends = self
            .solids
            .iter()
            .flat_map(|solid| [solid.begin_m, solid.end_m]);
        ends.chain(self.surfaces.iter().map(|hit| hit.distance_m))
    }
    fn touches(&self, other: &Self) -> bool {
        self.distances_m().any(|distance| {
            other
                .distances_m()
                .any(|near| (distance - near).abs() <= TOLERANCE_M)
        })
    }
}

/// A triangle as the rays of a grid see it.
struct ProjectedTriangle {
    corners: [DVec2; 3],
    distances_m: [f64; 3],
    /// Twice the area, below zero for a front.
    area: f64,
}

fn cross(a: DVec2, b: DVec2) -> f64 {
    a.x * b.y - a.y * b.x
}

impl ProjectedTriangle {
    fn new(triangle: &Triangle, grid: &RayGrid) -> Self {
        let [side_u, side_v] = grid.sides;
        let corners = triangle.map(|corner| DVec2::new(corner[side_u], corner[side_v]));
        Self {
            corners,
            distances_m: triangle.map(|corner| corner[grid.axis]),
            area: cross(corners[1] - corners[0], corners[2] - corners[0]),
        }
    }
    fn distance_at(&self, point: DVec2) -> Option<f64> {
        if self.area == 0.0 {
            return None;
        }
        let [a, b, c] = self.corners.map(|corner| corner - point);
        let share_a = cross(b, c) / self.area;
        let share_b = cross(c, a) / self.area;
        let shares = [share_a, share_b, 1.0 - share_a - share_b];
        let is_inside = shares.iter().all(|&share| share >= 0.0);
        let weighted = shares.iter().zip(self.distances_m);
        is_inside.then(|| weighted.map(|(share, distance)| share * distance).sum())
    }
}

/// How far the checked thing has to move along the rays and against them.
#[derive(Default)]
struct WaysOut {
    along_m: f64,
    against_m: f64,
}

impl WaysOut {
    fn need(&mut self, along_m: f64, against_m: f64) {
        self.along_m = self.along_m.max(along_m);
        self.against_m = self.against_m.max(against_m);
    }

    /// Returns whether the two overlap on this ray.
    fn add_overlaps(&mut self, checked: &RayContents, other: &RayContents) -> bool {
        let mut overlaps = false;
        for solid in &checked.solids {
            for blocking in &other.solids {
                if solid.end_m.min(blocking.end_m) > solid.begin_m.max(blocking.begin_m) {
                    self.need(
                        blocking.end_m - solid.begin_m,
                        solid.end_m - blocking.begin_m,
                    );
                    overlaps = true;
                }
            }
            // A thing leaves a surface only through its front.
            for surface in &other.surfaces {
                if solid.contains(surface.distance_m) {
                    if surface.enters {
                        self.need(f64::INFINITY, solid.end_m - surface.distance_m);
                    } else {
                        self.need(surface.distance_m - solid.begin_m, f64::INFINITY);
                    }
                    overlaps = true;
                }
            }
        }
        for surface in &checked.surfaces {
            for blocking in &other.solids {
                if blocking.contains(surface.distance_m) {
                    if surface.enters {
                        self.need(blocking.end_m - surface.distance_m, f64::INFINITY);
                    } else {
                        self.need(f64::INFINITY, surface.distance_m - blocking.begin_m);
                    }
                    overlaps = true;
                }
            }
        }
        overlaps
    }

    /// Below zero against the rays.
    fn shortest_m(&self) -> f64 {
        if self.along_m <= self.against_m {
            self.along_m
        } else {
            -self.against_m
        }
    }
}

#[derive(Default)]
pub struct Contact {
    pub touches: bool,
    /// The shortest move along one axis that ends the overlap.
    pub way_out_m: Option<DVec3>,
}

impl Contact {
    /// `shared` is the area where the two can meet.
    pub fn measure(checked: &[Triangle], other: &[Triangle], shared: &Bounds) -> Self {
        let mut contact = Self::default();
        let mut shortest_m = f64::INFINITY;
        for axis in 0..3 {
            let grid = RayGrid::new(axis, shared);
            let checked_rays = grid.shoot(checked, |_| true);
            let other_rays = grid.shoot(other, |ray| !checked_rays[ray].is_empty());
            let mut ways = WaysOut::default();
            let mut overlapping_rays = 0;
            for (checked, other) in checked_rays.iter().zip(&other_rays) {
                overlapping_rays += usize::from(ways.add_overlaps(checked, other));
                contact.touches |= checked.touches(other);
            }
            if overlapping_rays < LEAST_OVERLAPPING_RAYS {
                continue;
            }
            contact.touches = true;
            let way_m = ways.shortest_m();
            if way_m.abs() < shortest_m {
                shortest_m = way_m.abs();
                let mut way_out = DVec3::ZERO;
                way_out[axis] = way_m;
                contact.way_out_m = Some(way_out);
            }
        }
        contact.way_out_m = contact.way_out_m.filter(|_| shortest_m > TOLERANCE_M);
        contact
    }
}

/// The corners that are lowest, because thin legs can stand between the rays of a grid.
pub fn find_lowest_points(triangles: &[Triangle]) -> Vec<DVec3> {
    let mut points = triangles.as_flattened().to_vec();
    points.sort_by(|a, b| {
        let by_height = a.y.total_cmp(&b.y);
        by_height
            .then(a.x.total_cmp(&b.x))
            .then(a.z.total_cmp(&b.z))
    });
    points.dedup();
    points.truncate(MOST_LOWEST_POINTS);
    points
}

/// The smallest height of the checked thing above the other one, where that is under it.
pub fn measure_height_above(
    checked: &[Triangle],
    other: &[Triangle],
    checked_bounds: &Bounds,
) -> Option<f64> {
    let area = inflate(checked_bounds);
    let grid = RayGrid::new(1, &area);
    let checked_rays = grid.shoot(checked, |_| true);
    let other_rays = grid.shoot(other, |ray| !checked_rays[ray].is_empty());
    let mut height_m = f64::INFINITY;
    let mut stand_on = |bottom: f64, top: f64| {
        if top <= bottom {
            height_m = height_m.min(bottom - top);
        }
    };
    for (checked, other) in checked_rays.iter().zip(&other_rays) {
        for bottom in checked.distances_m() {
            other.distances_m().for_each(|top| stand_on(bottom, top));
        }
    }
    let lowest = find_lowest_points(checked);
    let [side_u, side_v] = grid.sides;
    for triangle in other {
        let projected = ProjectedTriangle::new(triangle, &grid);
        for point in &lowest {
            if let Some(top) = projected.distance_at(DVec2::new(point[side_u], point[side_v])) {
                stand_on(point.y, top);
            }
        }
    }
    height_m.is_finite().then_some(height_m)
}
