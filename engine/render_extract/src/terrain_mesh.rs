//! The mesh, the texture and the material that a terrain is drawn with.

use plana_asset::format::{
    LodSlice, MAX_MESH_LODS, MeshHeader, OctahedralNormal, OctahedralTangent, PixelFormat,
    StaticVertex, SubmeshRecord, TextureHeader, TextureSlot,
};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::terrain::{TILE_CELLS, Terrain};
use plana_asset::texture::{Mip, Texture};
use plana_core::math::Vec3;
use plana_physics::terrain::TerrainLayer;

const TILE_CORNERS: u32 = TILE_CELLS + 1;

/// One tile. The corners count from its own first one.
struct Tile<'a> {
    terrain: &'a Terrain,
    first: [u32; 2],
}

impl Tile<'_> {
    fn height_m(&self, [x, z]: [u32; 2]) -> f32 {
        self.terrain.height_m(self.first[0] + x, self.first[1] + z)
    }

    fn vertex(&self, [x, z]: [u32; 2], lowered_m: f32) -> StaticVertex {
        let (x, z) = (self.first[0] + x, self.first[1] + z);
        let header = &self.terrain.header;
        let position = self.terrain.corner_m(x, z);
        let normal = self.terrain.corner_normal(x, z);
        let tangent = Vec3::new(normal.y, -normal.x, 0.0).normalize();
        StaticVertex {
            position: [position.x, position.y - lowered_m, position.z],
            normal: OctahedralNormal::new(normal),
            tangent: OctahedralTangent::new(tangent.extend(1.0).to_array()),
            uv0: [
                (x as f32 + 0.5) / header.sample_count_x as f32,
                (z as f32 + 0.5) / header.sample_count_z as f32,
            ],
        }
    }

    /// How far a corner that a level leaves out lies from the triangle drawn in its place.
    fn lod_error_m(&self, step: u32) -> f32 {
        let cell_of = |at: u32| (at / step).min(TILE_CELLS / step - 1) * step;
        let mut largest_m: f32 = 0.0;
        for z in 0..TILE_CORNERS {
            for x in 0..TILE_CORNERS {
                let (cell_x, cell_z) = (cell_of(x), cell_of(z));
                let in_x = (x - cell_x) as f32 / step as f32;
                let in_z = (z - cell_z) as f32 / step as f32;
                let side = if in_x > in_z {
                    [cell_x + step, cell_z]
                } else {
                    [cell_x, cell_z + step]
                };
                let drawn_m = (1.0 - in_x.max(in_z)) * self.height_m([cell_x, cell_z])
                    + (in_x - in_z).abs() * self.height_m(side)
                    + in_x.min(in_z) * self.height_m([cell_x + step, cell_z + step]);
                largest_m = largest_m.max((drawn_m - self.height_m([x, z])).abs());
            }
        }
        largest_m
    }
}

fn corner_index([x, z]: [u32; 2]) -> u32 {
    z * TILE_CORNERS + x
}

/// The corners along the edges of a tile, counterclockwise seen from above.
fn edge_corner(edge: u32, along: u32) -> [u32; 2] {
    match edge {
        0 => [0, along],
        1 => [along, TILE_CELLS],
        2 => [TILE_CELLS, TILE_CELLS - along],
        _ => [TILE_CELLS - along, 0],
    }
}

/// Of the vertex that hangs below an edge corner.
fn skirt_index(edge: u32, along: u32) -> u32 {
    TILE_CORNERS * (TILE_CORNERS + edge) + along
}

fn append_level(indices: &mut Vec<u32>, step: u32) {
    let steps = || (0..TILE_CELLS).step_by(step as usize);
    for z in steps() {
        for x in steps() {
            let lowest = corner_index([x, z]);
            let highest = corner_index([x + step, z + step]);
            let near = corner_index([x, z + step]);
            let far = corner_index([x + step, z]);
            indices.extend([lowest, near, highest, lowest, highest, far]);
        }
    }
    for edge in 0..4 {
        for along in steps() {
            let top = corner_index(edge_corner(edge, along));
            let next_top = corner_index(edge_corner(edge, along + step));
            let bottom = skirt_index(edge, along);
            let next_bottom = skirt_index(edge, along + step);
            indices.extend([top, bottom, next_bottom, top, next_bottom, next_top]);
        }
    }
}

/// Neighbors may show different levels: a skirt around the tile hides the gap between them.
pub fn make_terrain_tile(terrain: &Terrain, [x, z]: [u32; 2], material_path: String) -> Mesh {
    let tile = Tile {
        terrain,
        first: [x * TILE_CELLS, z * TILE_CELLS],
    };
    let mut lod_errors_m = [0.0; MAX_MESH_LODS];
    for lod in 1..MAX_MESH_LODS {
        lod_errors_m[lod] = tile.lod_error_m(1 << lod).max(lod_errors_m[lod - 1]);
    }
    // The neighbor along an edge may be as far off the other way.
    let skirt_m = 2.0 * lod_errors_m[MAX_MESH_LODS - 1] + 0.05 * terrain.header.cell_size_m;

    let corners = (0..TILE_CORNERS).flat_map(|z| (0..TILE_CORNERS).map(move |x| [x, z]));
    let skirt =
        (0..4).flat_map(|edge| (0..TILE_CORNERS).map(move |along| edge_corner(edge, along)));
    let mut vertices: Vec<_> = corners.map(|corner| tile.vertex(corner, 0.0)).collect();
    vertices.extend(skirt.map(|corner| tile.vertex(corner, skirt_m)));

    let mut low = Vec3::splat(f32::MAX);
    let mut high = Vec3::splat(f32::MIN);
    for vertex in &vertices {
        low = low.min(Vec3::from(vertex.position));
        high = high.max(Vec3::from(vertex.position));
    }
    let center = (low + high) * 0.5;
    let bounding_sphere = center.extend((high - center).length()).to_array();
    let size = high - low;
    let longest_side_m = size.x.max(size.y).max(size.z);

    let mut indices = Vec::new();
    let lods = std::array::from_fn(|lod| {
        let first = indices.len();
        append_level(&mut indices, 1 << lod);
        LodSlice {
            first_index: first as u32,
            index_count: (indices.len() - first) as u32,
            simplify_error_relative: lod_errors_m[lod] / longest_side_m,
            reserved: 0,
        }
    });
    let submesh = SubmeshRecord {
        vertex_count: vertices.len() as u32,
        lod_count: MAX_MESH_LODS as u32,
        bounds_min: low.to_array(),
        bounds_max: high.to_array(),
        bounding_sphere,
        lods,
        ..SubmeshRecord::default()
    };
    Mesh {
        header: MeshHeader {
            total_vertex_count: vertices.len() as u32,
            total_index_count: indices.len() as u32,
            submesh_count: 1,
            bounds_min: low.to_array(),
            bounds_max: high.to_array(),
            bounding_sphere,
            ..MeshHeader::default()
        },
        submeshes: vec![submesh],
        material_paths: vec![material_path],
        vertices,
        indices,
        ..Mesh::default()
    }
}

/// Whether a tile looks the same in two terrains of one size.
pub fn is_same_tile(before: &Terrain, after: &Terrain, [x, z]: [u32; 2]) -> bool {
    // The normals along the edge of a tile depend on the corners one cell further out.
    let corners = |tile: u32, sample_count: u32| {
        let first = (tile * TILE_CELLS).saturating_sub(1);
        first as usize..((tile + 1) * TILE_CELLS + 2).min(sample_count) as usize
    };
    let columns = corners(x, after.header.sample_count_x);
    let row_length = after.header.sample_count_x as usize;
    corners(z, after.header.sample_count_z).all(|row| {
        let row = row * row_length + columns.start..row * row_length + columns.end;
        before.heights[row.clone()] == after.heights[row]
    })
}

/// Half the size, each texel the mean of the four it covers.
fn halve(larger: &Mip) -> Mip {
    let read = |x: u32, y: u32, channel: usize| {
        let texel = y.min(larger.height - 1) as usize * larger.width as usize
            + x.min(larger.width - 1) as usize;
        u32::from(larger.pixels[4 * texel + channel])
    };
    let width = (larger.width / 2).max(1);
    let height = (larger.height / 2).max(1);
    let mut pixels = Vec::with_capacity(4 * width as usize * height as usize);
    for y in 0..height {
        for x in 0..width {
            for channel in 0..4 {
                let covered = [(0, 0), (1, 0), (0, 1), (1, 1)];
                let sum: u32 = covered
                    .iter()
                    .map(|(right, down)| read(2 * x + right, 2 * y + down, channel))
                    .sum();
                pixels.push(((sum + 2) / 4) as u8);
            }
        }
    }
    Mip {
        level: larger.level + 1,
        layer: 0,
        width,
        height,
        pixels,
    }
}

/// The share of each layer, one texel for each corner of a cell.
pub fn make_weights_texture(terrain: &Terrain) -> Texture {
    let weights = terrain.layer_weights_rgba8.iter();
    let mut mips = vec![Mip {
        level: 0,
        layer: 0,
        width: terrain.header.sample_count_x,
        height: terrain.header.sample_count_z,
        pixels: weights.flat_map(|weights| weights.to_le_bytes()).collect(),
    }];
    while let Some(last) = mips.last()
        && (last.width > 1 || last.height > 1)
    {
        mips.push(halve(last));
    }
    Texture {
        logical_path: String::new(),
        content_hash: None,
        header: TextureHeader {
            width: terrain.header.sample_count_x,
            height: terrain.header.sample_count_z,
            array_layers: 1,
            mip_levels: mips.len() as u32,
            pixel_format: PixelFormat::Rgba8Unorm,
            is_cubemap: 0,
            is_normal_map: 0,
            is_srgb: 0,
            is_opaque: 0,
            reserved: [0; 2],
        },
        mips,
    }
}

pub fn make_terrain_material(layers: &[TerrainLayer], weights_texture_path: String) -> Material {
    // The shader tells places apart up to 1024 m and shows each picture at 3/4 of its rate as well.
    const PATTERN_PERIOD_M: f32 = 256.0;
    const MIN_TILE_SIZE_M: f32 = 0.01;
    let mut material = Material {
        custom_shader: Some("engine://shaders/TerrainSurface.slang".to_owned()),
        ..Material::default()
    };
    material.textures[TextureSlot::Custom] = Some(weights_texture_path);
    let slots = material.layer_materials.iter_mut();
    let sizes = material.record.custom_params.iter_mut();
    for ((path, size_m), layer) in slots.zip(sizes).zip(layers) {
        let repeats = (PATTERN_PERIOD_M / layer.tile_size_m.max(MIN_TILE_SIZE_M)).round();
        layer.material_asset_path.as_str().clone_into(path);
        *size_m = PATTERN_PERIOD_M / repeats.max(1.0);
    }
    material
}
