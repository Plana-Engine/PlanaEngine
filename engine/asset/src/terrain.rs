//! The ground: the meshes that a `.terrain.json` is cooked into, and what is where on them.

use std::sync::Arc;

use plana_core::math::{Vec2, Vec3, Vec4};

use crate::asset_manager::AssetManager;
use crate::lease::Lease;
use crate::mesh::Mesh;
use crate::source_files::TERRAIN_SUFFIX;

/// Whether the path names a terrain or one of the meshes that it is made of.
pub fn is_terrain(path: &str) -> bool {
    let of_terrain = |start: &str| start.ends_with(TERRAIN_SUFFIX);
    of_terrain(path)
        || path
            .rsplit_once('/')
            .is_some_and(|(start, _)| of_terrain(start))
}

/// A place on the ground, in the space of the terrain.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GroundPoint {
    pub height_m: f32,
    pub normal: Vec3,
    /// How much of each ground material lies there. They add up to 1, or to 0 on a road.
    pub layer_weights: Vec4,
    /// How deep feet sink in when it is soaked.
    pub mud_depth_m: f32,
    /// Which part of the ground there is mud, from 0 to 1.
    pub mud_share: f32,
}

/// The triangles of a mesh that one can stand on, by the squares of a grid that they are over.
#[derive(Clone, Debug, Default)]
pub struct GroundIndex {
    low_m: Vec2,
    square_m: Vec2,
    counts: [u32; 2],
    /// Where the triangles of each square begin; one more at the end.
    starts: Vec<u32>,
    triangles: Vec<[u32; 3]>,
}

impl GroundIndex {
    pub fn new(mesh: &Mesh) -> Self {
        const TRIANGLES_PER_SQUARE: f32 = 2.0;
        const MOST_SQUARES: f32 = 512.0;
        let at = |index: u32| {
            let [x, _, z] = mesh.vertices[index as usize].position;
            Vec2::new(x, z)
        };
        let finest = mesh.submeshes.iter().flat_map(|submesh| {
            let slice = submesh.lods[0];
            let first = slice.first_index as usize;
            let indices = &mesh.indices[first..first + slice.index_count as usize];
            let triangles = indices.as_chunks::<3>().0.iter();
            triangles.map(|corners| corners.map(|corner| submesh.base_vertex + corner))
        });
        // The normal of one that faces up points up.
        let faces_up = |corners: &[u32; 3]| {
            let [a, b, c] = corners.map(at);
            (b - a).perp_dot(c - a) < 0.0
        };
        let upward: Vec<[u32; 3]> = finest.filter(faces_up).collect();
        let corners = || upward.iter().flatten().map(|&corner| at(corner));
        let low_m = corners().reduce(Vec2::min).unwrap_or_default();
        let high_m = corners().reduce(Vec2::max).unwrap_or_default();
        let size_m = (high_m - low_m).max(Vec2::splat(1.0e-3));
        let wanted = (upward.len() as f32 / TRIANGLES_PER_SQUARE).max(1.0);
        let square_m = (size_m.x * size_m.y / wanted).sqrt();
        let counts = (size_m / square_m).ceil();
        let counts = counts.clamp(Vec2::ONE, Vec2::splat(MOST_SQUARES));
        let mut index = Self {
            low_m,
            square_m: size_m / counts,
            counts: [counts.x as u32, counts.y as u32],
            starts: Vec::new(),
            triangles: Vec::new(),
        };
        let square_count = (index.counts[0] * index.counts[1]) as usize;
        let mut squares: Vec<(u32, u32)> = Vec::with_capacity(2 * upward.len());
        for (number, corners) in (0..).zip(&upward) {
            let [a, b, c] = corners.map(at);
            let first = index.square_of(a.min(b).min(c));
            let last = index.square_of(a.max(b).max(c));
            for z in first[1]..=last[1] {
                squares.extend((first[0]..=last[0]).map(|x| (z * index.counts[0] + x, number)));
            }
        }
        squares.sort_unstable();
        index.starts = vec![0; square_count + 1];
        for (square, _) in &squares {
            index.starts[*square as usize + 1] += 1;
        }
        for square in 0..square_count {
            index.starts[square + 1] += index.starts[square];
        }
        let triangles = squares.iter().map(|(_, number)| upward[*number as usize]);
        index.triangles = triangles.collect();
        index
    }

    fn square_of(&self, at: Vec2) -> [u32; 2] {
        let square = (at - self.low_m) / self.square_m;
        [
            (square.x.max(0.0) as u32).min(self.counts[0] - 1),
            (square.y.max(0.0) as u32).min(self.counts[1] - 1),
        ]
    }

    fn triangles_at(&self, at: Vec2) -> &[[u32; 3]] {
        let high_m =
            self.low_m + self.square_m * Vec2::new(self.counts[0] as f32, self.counts[1] as f32);
        const ROUNDING_M: f32 = 1.0e-3;
        let is_beside = at.cmplt(self.low_m - ROUNDING_M).any()
            || at.cmpgt(high_m + ROUNDING_M).any()
            || self.triangles.is_empty();
        if is_beside {
            return &[];
        }
        let [x, z] = self.square_of(at);
        let square = (z * self.counts[0] + x) as usize;
        &self.triangles[self.starts[square] as usize..self.starts[square + 1] as usize]
    }
}

impl Mesh {
    /// Every place of the ground on a vertical line. On an edge there can be two at one height.
    pub fn ground_at(&self, xz_m: Vec2) -> impl Iterator<Item = GroundPoint> {
        let index = self.ground.get_or_init(|| GroundIndex::new(self));
        let triangles = index.triangles_at(xz_m).iter();
        triangles.filter_map(move |corners| self.point_in(corners, xz_m))
    }

    fn point_in(&self, corners: &[u32; 3], xz_m: Vec2) -> Option<GroundPoint> {
        /// A line through an edge or a corner hits the triangle on one side at least.
        const ROUNDING: f32 = 1.0e-4;
        let vertices = corners.map(|corner| &self.vertices[corner as usize]);
        let [a, b, c] = vertices.map(|vertex| Vec2::new(vertex.position[0], vertex.position[2]));
        let area = (b - a).perp_dot(c - a);
        let of_b = (xz_m - a).perp_dot(c - a) / area;
        let of_c = (b - a).perp_dot(xz_m - a) / area;
        let shares = [1.0 - of_b - of_c, of_b, of_c];
        if !shares.iter().all(|share| *share >= -ROUNDING) {
            return None;
        }
        let mut point = GroundPoint {
            height_m: 0.0,
            normal: Vec3::ZERO,
            layer_weights: Vec4::ZERO,
            mud_depth_m: 0.0,
            mud_share: 0.0,
        };
        for ((vertex, corner), share) in vertices.iter().zip(corners).zip(shares) {
            point.height_m += vertex.position[1] * share;
            point.normal += vertex.normal.direction() * share;
            let extra = self.extra_vertices.get(*corner as usize);
            let layers = if self.has_colors() {
                let color = extra.map_or(0, |extra| extra.color0_rgba8);
                Vec4::from_array(color.to_le_bytes().map(f32::from)) / 255.0
            } else if extra.is_some() {
                // A road, on which nothing grows.
                Vec4::ZERO
            } else {
                Vec4::X
            };
            point.layer_weights += layers * share;
            let [mud_depth_m, mud_share] = extra.map_or([0.0; 2], |extra| extra.uv1);
            point.mud_depth_m += mud_depth_m * share;
            point.mud_share += mud_share * share;
        }
        point.normal = point.normal.normalize_or(Vec3::Y);
        let sum = point.layer_weights.element_sum();
        if sum > 0.0 {
            point.layer_weights /= sum;
        }
        Some(point)
    }

    /// Of a terrain.
    pub fn has_mud(&self) -> bool {
        is_terrain(&self.logical_path) && self.extra_vertices.iter().any(|extra| extra.uv1[1] > 0.0)
    }
}

/// The meshes of a terrain; one of them alone is a terrain, too.
#[derive(Clone, Debug, Default)]
pub struct Terrain {
    pub meshes: Vec<Lease<Mesh>>,
}

/// The paths of the meshes of a terrain.
pub fn terrain_meshes(assets: &AssetManager, path: &str) -> Vec<String> {
    match assets.cooked_model(path) {
        Some(model) => (model.nodes.iter())
            .filter_map(|node| node.mesh_path.clone())
            .collect(),
        None => vec![path.to_owned()],
    }
}

impl Terrain {
    /// `None` when the path names something else.
    pub fn load(assets: &AssetManager, path: &str) -> Option<Self> {
        is_terrain(path).then(|| {
            let meshes = terrain_meshes(assets, path);
            Self {
                meshes: meshes.iter().map(|mesh| assets.load(mesh)).collect(),
            }
        })
    }

    pub fn wait(&self) {
        self.meshes.iter().for_each(Lease::wait);
    }

    pub fn loaded(&self) -> impl Iterator<Item = &Arc<Mesh>> {
        self.meshes.iter().filter_map(Lease::get)
    }

    /// Every place of the ground on a vertical line, those of a cave too.
    pub fn points_at(&self, xz_m: Vec2) -> impl Iterator<Item = GroundPoint> {
        self.loaded()
            .filter(move |mesh| {
                let ([low_x, _, low_z], [high_x, _, high_z]) =
                    (mesh.header.bounds_min, mesh.header.bounds_max);
                xz_m.cmpge(Vec2::new(low_x, low_z)).all()
                    && xz_m.cmple(Vec2::new(high_x, high_z)).all()
            })
            .flat_map(move |mesh| mesh.ground_at(xz_m))
    }

    /// The ground that has the open sky above it.
    pub fn top_at(&self, xz_m: Vec2) -> Option<GroundPoint> {
        self.points_at(xz_m)
            .max_by(|a, b| a.height_m.total_cmp(&b.height_m))
    }

    /// The ground nearest to a place, above it or below.
    pub fn nearest_to(&self, place: Vec3) -> Option<GroundPoint> {
        let away_m = |point: &GroundPoint| (point.height_m - place.y).abs();
        self.points_at(Vec2::new(place.x, place.z))
            .min_by(|a, b| away_m(a).total_cmp(&away_m(b)))
    }
}
