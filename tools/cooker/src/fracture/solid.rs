//! What is inside a model, for meshes that are open, overlap or have no inside of their own.

use plana_core::math::DVec3;
use rayon::prelude::*;

use crate::fracture::winding::Winding;

/// How far each point of a grid is from the surface; negative inside.
pub struct Solid {
    pub low: DVec3,
    pub step_m: f64,
    /// Only the outer layer of what the surface encloses is solid.
    wall_m: Option<f64>,
    counts: [usize; 3],
    distances_m: Vec<f64>,
}

fn closest_on_triangle(point: DVec3, [a, b, c]: [DVec3; 3]) -> DVec3 {
    let (ab, ac, ap) = (b - a, c - a, point - a);
    let (d1, d2) = (ab.dot(ap), ac.dot(ap));
    if d1 <= 0.0 && d2 <= 0.0 {
        return a;
    }
    let bp = point - b;
    let (d3, d4) = (ab.dot(bp), ac.dot(bp));
    if d3 >= 0.0 && d4 <= d3 {
        return b;
    }
    let beside_ab = d1 * d4 - d3 * d2;
    if beside_ab <= 0.0 && d1 >= 0.0 && d3 <= 0.0 {
        return a + ab * (d1 / (d1 - d3));
    }
    let cp = point - c;
    let (d5, d6) = (ab.dot(cp), ac.dot(cp));
    if d6 >= 0.0 && d5 <= d6 {
        return c;
    }
    let beside_ac = d5 * d2 - d1 * d6;
    if beside_ac <= 0.0 && d2 >= 0.0 && d6 <= 0.0 {
        return a + ac * (d2 / (d2 - d6));
    }
    let beside_bc = d3 * d6 - d5 * d4;
    if beside_bc <= 0.0 && d4 >= d3 && d5 >= d6 {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    let whole = beside_bc + beside_ac + beside_ab;
    a + ab * (beside_ac / whole) + ac * (beside_ab / whole)
}

/// The triangles between inside and outside. Those of parts that reach into each other are not all of them.
fn surface_of(triangles: &[[DVec3; 3]], winding: &Winding, step_m: f64) -> Vec<[DVec3; 3]> {
    let longest_m = 4.0 * step_m;
    let mut small = Vec::new();
    let mut waiting = triangles.to_vec();
    while let Some([a, b, c]) = waiting.pop() {
        let edges = [[a, b, c], [b, c, a], [c, a, b]];
        let length = |[a, b, _]: &[DVec3; 3]| a.distance_squared(*b);
        let longest = edges
            .into_iter()
            .max_by(|a, b| length(a).total_cmp(&length(b)));
        let [a, b, c] = longest.unwrap_or([a, b, c]);
        if a.distance(b) > longest_m {
            let middle = (a + b) * 0.5;
            waiting.extend([[a, middle, c], [middle, b, c]]);
        } else {
            small.push([a, b, c]);
        }
    }
    let is_between = |&[a, b, c]: &[DVec3; 3]| {
        let beside = (b - a).cross(c - a).normalize_or_zero() * (0.3 * step_m);
        let middle = (a + b + c) / 3.0;
        winding.is_inside(middle + beside) != winding.is_inside(middle - beside)
    };
    small.into_par_iter().filter(is_between).collect()
}

impl Solid {
    /// `None` for a model without a size.
    pub fn new(triangles: &[[DVec3; 3]], wall_thickness_m: Option<f64>) -> Option<Self> {
        const CELLS: f64 = 1.2e6;
        const MOST_CELLS_PER_SIDE: f64 = 360.0;
        const MARGIN: f64 = 3.0;
        let corners = || triangles.iter().flatten().copied();
        let low = corners().reduce(DVec3::min)?;
        let size = corners().reduce(DVec3::max)? - low;
        let longest = size.max_element();
        if !longest.is_finite() || longest <= 0.0 {
            return None;
        }
        let filled = size.max(DVec3::splat(longest / 40.0));
        let step_m = (filled.element_product() / CELLS)
            .cbrt()
            .max(longest / MOST_CELLS_PER_SIDE);
        let low = low - DVec3::splat(MARGIN * step_m);
        let counts = (size / step_m).to_array().map(|side| side as usize + 7);
        let count = counts.iter().product();
        let wall_m = wall_thickness_m.map(|wall| wall.max(2.5 * step_m));
        let mut solid = Self {
            low,
            step_m,
            wall_m,
            counts,
            distances_m: vec![0.0; count],
        };
        let winding = Winding::new(triangles);
        let surface = surface_of(triangles, &winding, step_m);
        solid.measure(&surface, &winding, wall_m.unwrap_or(0.0) + 1.7 * step_m);
        Some(solid)
    }

    fn index(&self, [x, y, z]: [usize; 3]) -> usize {
        (z * self.counts[1] + y) * self.counts[0] + x
    }
    fn place(&self, index: usize) -> [usize; 3] {
        let row = index / self.counts[0];
        [
            index % self.counts[0],
            row % self.counts[1],
            row / self.counts[1],
        ]
    }
    fn position(&self, index: usize) -> DVec3 {
        let [x, y, z] = self.place(index);
        self.low + DVec3::new(x as f64, y as f64, z as f64) * self.step_m
    }

    /// Exact up to the reach; what is farther away is at the reach.
    fn measure(&mut self, surface: &[[DVec3; 3]], winding: &Winding, reach_m: f64) {
        let mut distances_m = vec![reach_m; self.distances_m.len()];
        for corners in surface {
            let [a, b, c] = *corners;
            let first = (a.min(b).min(c) - self.low - DVec3::splat(reach_m)) / self.step_m;
            let last = (a.max(b).max(c) - self.low + DVec3::splat(reach_m)) / self.step_m;
            let first = first.ceil().max(DVec3::ZERO).to_array();
            let last = last.floor().max(DVec3::ZERO).to_array();
            let [xs, ys, zs] = [0, 1, 2].map(|axis| {
                first[axis] as usize..=(last[axis] as usize).min(self.counts[axis] - 1)
            });
            for z in zs {
                for y in ys.clone() {
                    for x in xs.clone() {
                        let index = self.index([x, y, z]);
                        let point = self.position(index);
                        let distance_m = point.distance(closest_on_triangle(point, *corners));
                        distances_m[index] = distances_m[index].min(distance_m);
                    }
                }
            }
        }
        let signed = distances_m
            .into_par_iter()
            .enumerate()
            .map(|(index, distance_m)| {
                if winding.is_inside(self.position(index)) {
                    -distance_m
                } else {
                    distance_m
                }
            });
        self.distances_m = signed.collect();
    }

    pub fn high(&self) -> DVec3 {
        let [x, y, z] = self.counts.map(|count| (count - 1) as f64);
        self.low + DVec3::new(x, y, z) * self.step_m
    }

    /// Whether the point is on the inner side of the wall.
    pub fn is_on_inner_side(&self, point: DVec3) -> bool {
        (self.wall_m).is_some_and(|wall_m| self.outer_distance_m(point) < -0.5 * wall_m)
    }

    fn within_wall(&self, distance_m: f64) -> f64 {
        self.wall_m
            .map_or(distance_m, |wall_m| distance_m.max(-wall_m - distance_m))
    }

    /// To what is solid.
    pub fn distance_m(&self, point: DVec3) -> f64 {
        self.within_wall(self.outer_distance_m(point))
    }

    /// Back onto the surface what stands out of it.
    pub fn keep_inside(&self, point: DVec3) -> DVec3 {
        let outside_m = self.outer_distance_m(point);
        if outside_m <= 0.0 {
            return point;
        }
        let slope = DVec3::AXES.map(|axis| {
            let beside = axis * self.step_m;
            self.outer_distance_m(point + beside) - self.outer_distance_m(point - beside)
        });
        point - DVec3::from(slope).normalize_or_zero() * outside_m
    }

    fn outer_distance_m(&self, point: DVec3) -> f64 {
        let cell = (point - self.low) / self.step_m;
        let axis = |along: f64, count: usize| {
            let along = along.clamp(0.0, count as f64 - 1.001);
            (along as usize, along.fract())
        };
        let (x, across_x) = axis(cell.x, self.counts[0]);
        let (y, across_y) = axis(cell.y, self.counts[1]);
        let (z, across_z) = axis(cell.z, self.counts[2]);
        let mix = |from: f64, to: f64, share: f64| from + (to - from) * share;
        let line = |y: usize, z: usize| {
            let first = self.index([x, y, z]);
            mix(
                self.distances_m[first],
                self.distances_m[first + 1],
                across_x,
            )
        };
        let plane = |z: usize| mix(line(y, z), line(y + 1, z), across_y);
        mix(plane(z), plane(z + 1), across_z)
    }

    /// The points of the grid that lie well inside.
    pub fn inner_points(&self) -> Vec<DVec3> {
        let is_inner =
            |&index: &usize| self.within_wall(self.distances_m[index]) < -0.4 * self.step_m;
        let inner = (0..self.distances_m.len()).filter(is_inner);
        inner.map(|index| self.position(index)).collect()
    }
}
