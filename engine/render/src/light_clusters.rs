//! Which lights and decals reach each part of the view, so that a pixel looks only at those near it. The view is cut
//! into tiles across the picture and into slices of growing depth.

use plana_core::math::{self, Vec2, Vec3};

use crate::camera::{Camera, ViewShape};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ClusterGrid {
    pub tiles_x: u32,
    pub tiles_y: u32,
    pub slices: u32,
    pub max_items_per_cluster: u32,
}

impl Default for ClusterGrid {
    fn default() -> Self {
        Self {
            tiles_x: 16,
            tiles_y: 9,
            slices: 24,
            max_items_per_cluster: 64,
        }
    }
}

impl ClusterGrid {
    pub fn cluster_count(&self) -> usize {
        (self.tiles_x * self.tiles_y * self.slices) as usize
    }

    fn cluster_index(&self, tile_x: u32, tile_y: u32, slice: u32) -> u32 {
        (slice * self.tiles_y + tile_y) * self.tiles_x + tile_x
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClusterView {
    pub shape: ViewShape,
    pub near_plane_m: f32,
    pub far_plane_m: f32,
}

impl ClusterView {
    pub fn of_camera(camera: &Camera) -> Self {
        Self {
            shape: camera.view_shape(),
            near_plane_m: camera.near_plane_m,
            far_plane_m: camera.far_plane_m,
        }
    }
}

/// A box along the axes of the view.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClusterBounds {
    pub min: Vec3,
    pub max: Vec3,
}

/// Something in the space of the view, with -Z forward, that is looked up by cluster.
pub trait ClusterShape {
    fn center(&self) -> Vec3;
    /// How far it reaches from its center along each axis of the view.
    fn reach(&self) -> Vec3;
    /// For a cluster that `reach` finds near enough.
    fn touches(&self, cluster: &ClusterBounds) -> bool;
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Sphere {
    pub center: Vec3,
    pub radius_m: f32,
}

impl Sphere {
    /// Around the cone of a spot light.
    pub fn around_cone(apex: Vec3, direction: Vec3, range_m: f32, outer_radians: f32) -> Self {
        let angle = outer_radians.clamp(0.0, 89.9_f32.to_radians());
        let (sin, cos) = angle.sin_cos();
        if angle <= 45.0_f32.to_radians() {
            let radius_m = range_m / (2.0 * cos);
            return Self {
                center: apex + direction * radius_m,
                radius_m,
            };
        }
        Self {
            center: apex + direction * (range_m * cos),
            radius_m: range_m * sin,
        }
    }

    pub fn is_in_view(&self, view: &ClusterView) -> bool {
        let depth = -self.center.z;
        let half = view.shape.half_extent_at(depth);
        let secant = |slope: f32| (1.0 + slope * slope).sqrt();
        let slope = view.shape.half_slope;
        depth + self.radius_m >= view.near_plane_m
            && depth - self.radius_m <= view.far_plane_m
            && self.center.x.abs() - half.x <= self.radius_m * secant(slope.x)
            && self.center.y.abs() - half.y <= self.radius_m * secant(slope.y)
    }
}

impl ClusterShape for Sphere {
    fn center(&self) -> Vec3 {
        self.center
    }
    fn reach(&self) -> Vec3 {
        Vec3::splat(self.radius_m)
    }
    fn touches(&self, cluster: &ClusterBounds) -> bool {
        let away = self.center - self.center.max(cluster.min).min(cluster.max);
        away.dot(away) <= self.radius_m * self.radius_m
    }
}

/// A box turned any way. A decal is flat, so a sphere around it would reach clusters that the decal is far from.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TurnedBox {
    pub center: Vec3,
    /// Each from the center to the middle of a side, at right angles to the others.
    pub half_axes: [Vec3; 3],
}

impl ClusterShape for TurnedBox {
    fn center(&self) -> Vec3 {
        self.center
    }
    fn reach(&self) -> Vec3 {
        let [x, y, z] = self.half_axes.map(Vec3::abs);
        x + y + z
    }
    /// Looks for a gap along the axes of the box; `reach` has looked along those of the view. What only a gap across
    /// two edges tells apart counts as touching.
    fn touches(&self, cluster: &ClusterBounds) -> bool {
        let from_center = (cluster.min + cluster.max) * 0.5 - self.center;
        let cluster_reach = (cluster.max - cluster.min) * 0.5;
        self.half_axes.iter().all(|&axis| {
            let reach = axis.dot(axis) + axis.abs().dot(cluster_reach);
            from_center.dot(axis).abs() <= reach * 1.0001
        })
    }
}

/// The lists of all clusters. Built anew for each frame in the same memory.
#[derive(Clone, Debug, Default)]
pub struct Clusters {
    grid: ClusterGrid,
    /// Where the list of each cluster starts in `items`, and how long it is.
    pub ranges: Vec<[u32; 2]>,
    /// Indices of the shapes, in the order of the shapes within each cluster.
    pub items: Vec<u32>,
    /// The slice of a depth is `ln(depth) * z_scale + z_bias`.
    pub z_scale: f32,
    pub z_bias: f32,
    /// How many times a shape found a cluster full.
    pub dropped: u32,
    /// Cluster and shape.
    pairs: Vec<[u32; 2]>,
}

/// The sides of each tile in one slice, as the smallest and the largest place across the view.
struct TileSpans {
    columns: Vec<[f32; 2]>,
    rows: Vec<[f32; 2]>,
    near_m: f32,
    far_m: f32,
}

impl TileSpans {
    fn new(grid: &ClusterGrid, shape: ViewShape, near_m: f32, far_m: f32) -> Self {
        let (near, far) = (shape.half_extent_at(near_m), shape.half_extent_at(far_m));
        let spans = |tiles: u32, half: [f32; 2], side: fn(f32) -> f32| {
            (0..tiles)
                .map(|tile| {
                    let ndc = |tile: u32| side(2.0 * tile as f32 / tiles as f32);
                    let corners = [ndc(tile), ndc(tile + 1)].map(|ndc| half.map(|half| ndc * half));
                    let corners = corners.as_flattened();
                    [
                        corners.iter().copied().fold(f32::INFINITY, f32::min),
                        corners.iter().copied().fold(f32::NEG_INFINITY, f32::max),
                    ]
                })
                .collect()
        };
        Self {
            columns: spans(grid.tiles_x, [near.x, far.x], |across| across - 1.0),
            rows: spans(grid.tiles_y, [near.y, far.y], |down| 1.0 - down),
            near_m,
            far_m,
        }
    }
}

impl Clusters {
    pub fn new(grid: ClusterGrid) -> Self {
        Self {
            grid,
            ..Self::default()
        }
    }

    pub fn grid(&self) -> &ClusterGrid {
        &self.grid
    }

    pub fn build<S: ClusterShape>(&mut self, view: &ClusterView, shapes: &[S]) {
        let grid = self.grid;
        let near_m = math::max(view.near_plane_m, 1.0e-3);
        let far_m = math::max(view.far_plane_m, near_m * 1.01);
        let slices = grid.slices as f32;
        let log_range = (far_m / near_m).ln();
        self.z_scale = slices / log_range;
        self.z_bias = -slices * near_m.ln() / log_range;
        self.dropped = 0;
        self.pairs.clear();
        self.ranges.clear();
        self.ranges.resize(grid.cluster_count(), [0, 0]);
        self.items.clear();
        if shapes.is_empty() {
            return;
        }

        let depth_of = |slice: u32| near_m * (far_m / near_m).powf(slice as f32 / slices);
        let spans: Vec<_> = (0..grid.slices)
            .map(|slice| TileSpans::new(&grid, view.shape, depth_of(slice), depth_of(slice + 1)))
            .collect();
        for (index, shape) in (0..).zip(shapes) {
            let (depth, reach) = (-shape.center().z, shape.reach().z);
            let is_in_depth = depth + reach >= near_m && depth - reach <= far_m;
            if reach <= 0.0 || !is_in_depth {
                continue;
            }
            for slice in self.slice_of(depth - reach)..=self.slice_of(depth + reach) {
                self.add_to_slice(shape, index, slice, &spans[slice as usize]);
            }
        }
        self.sort_pairs();
    }

    fn slice_of(&self, depth: f32) -> u32 {
        let slice = math::max(depth, 1.0e-4).ln() * self.z_scale + self.z_bias;
        (slice.max(0.0) as u32).min(self.grid.slices - 1)
    }

    fn add_to_slice(
        &mut self,
        shape: &impl ClusterShape,
        index: u32,
        slice: u32,
        tiles: &TileSpans,
    ) {
        let center = shape.center();
        // A little wider than the shape, so that rounding never drops a cluster that `touches` would accept.
        let reach = shape.reach() * 1.0001 + Vec3::splat(1.0e-5);
        let overlaps = |center: f32, reach: f32, [low, high]: [f32; 2]| {
            center + reach >= low && center - reach <= high
        };
        for (tile_y, &row) in (0..).zip(&tiles.rows) {
            if !overlaps(center.y, reach.y, row) {
                continue;
            }
            for (tile_x, &column) in (0..).zip(&tiles.columns) {
                let bounds = ClusterBounds {
                    min: Vec3::new(column[0], row[0], -tiles.far_m),
                    max: Vec3::new(column[1], row[1], -tiles.near_m),
                };
                if overlaps(center.x, reach.x, column) && shape.touches(&bounds) {
                    let cluster = self.grid.cluster_index(tile_x, tile_y, slice);
                    let [_, count] = &mut self.ranges[cluster as usize];
                    if *count < self.grid.max_items_per_cluster {
                        *count += 1;
                        self.pairs.push([cluster, index]);
                    } else {
                        self.dropped += 1;
                    }
                }
            }
        }
    }

    /// Turns the pairs into one list, with the items of a cluster side by side.
    fn sort_pairs(&mut self) {
        let mut end = 0;
        for [start, count] in &mut self.ranges {
            *start = end;
            end += std::mem::take(count);
        }
        self.items.resize(self.pairs.len(), 0);
        for &[cluster, item] in &self.pairs {
            let [start, count] = &mut self.ranges[cluster as usize];
            self.items[(*start + *count) as usize] = item;
            *count += 1;
        }
    }

    /// The cluster of a place in the picture, from (0, 0) at its top left to (1, 1), as the shaders look it up.
    pub fn cluster_at(&self, uv: Vec2, depth_m: f32) -> usize {
        let grid = &self.grid;
        let tile = |at: f32, tiles: u32| ((at * tiles as f32) as u32).min(tiles - 1);
        let (tile_x, tile_y) = (tile(uv.x, grid.tiles_x), tile(uv.y, grid.tiles_y));
        grid.cluster_index(tile_x, tile_y, self.slice_of(depth_m)) as usize
    }

    pub fn items_of(&self, cluster: usize) -> &[u32] {
        let [start, count] = self.ranges[cluster].map(|value| value as usize);
        &self.items[start..start + count]
    }
}
