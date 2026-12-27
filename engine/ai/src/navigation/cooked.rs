//! The file of baked tiles. Each has the hash of its triangles, so that a changed part of the level is baked again.

use std::collections::BTreeMap;
use std::sync::Arc;

use bytemuck::{Pod, Zeroable, bytes_of, cast_slice, pod_read_unaligned};
use navmesh_rs::detour::NAVMESH_VERSION;
use plana_core::hash::hash_bytes64;

use super::navigation_mesh::{MAX_TILES, NavigationMeshConfig, Tile, TileKey, Triangle};
use super::tiles::{BakedTile, HeightLayer};

const MAGIC: u32 = u32::from_le_bytes(*b"PNAV");
const VERSION: u32 = 2;

#[derive(Clone, Copy, PartialEq, Pod, Zeroable)]
#[repr(C)]
struct Header {
    magic: u32,
    version: u32,
    detour_version: i32,
    agent_radius_m: f32,
    agent_height_m: f32,
    agent_climb_m: f32,
    max_slope_deg: f32,
    cell_height_m: f32,
    tile_size_cells: i32,
}

impl Header {
    fn new(config: &NavigationMeshConfig) -> Self {
        Self {
            magic: MAGIC,
            version: VERSION,
            detour_version: NAVMESH_VERSION,
            agent_radius_m: config.agent_radius_m,
            agent_height_m: config.agent_height_m,
            agent_climb_m: config.agent_climb_m,
            max_slope_deg: config.max_slope.0,
            cell_height_m: config.cell_height_m,
            tile_size_cells: config.tile_size_cells,
        }
    }
}

/// Then come the tile's data and its layers.
#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct TileRecord {
    triangles_hash: u64,
    x: i32,
    z: i32,
    data_size: u64,
    layer_count: u64,
}

/// Then come the heights, areas and connections.
#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct LayerRecord {
    low: [f32; 3],
    high: [f32; 3],
}

fn hash_of(triangles: &[Triangle]) -> u64 {
    hash_bytes64(cast_slice(triangles))
}

pub(crate) fn write<'a>(
    config: &NavigationMeshConfig,
    tiles: impl Iterator<Item = (TileKey, &'a Tile, Option<&'a Arc<Vec<HeightLayer>>>)>,
) -> Vec<u8> {
    let mut out = bytes_of(&Header::new(config)).to_vec();
    for ((x, z), tile, layers) in tiles {
        let data = tile.baked.as_ref().map_or(&[][..], |baked| &baked.data);
        let layers = layers.map_or(&[][..], |layers| layers);
        out.extend_from_slice(bytes_of(&TileRecord {
            triangles_hash: hash_of(&tile.triangles),
            x,
            z,
            data_size: data.len() as u64,
            layer_count: layers.len() as u64,
        }));
        out.extend_from_slice(data);
        for layer in layers {
            out.extend_from_slice(bytes_of(&LayerRecord {
                low: layer.low,
                high: layer.high,
            }));
            for values in [&layer.heights, &layer.areas, &layer.connections] {
                out.extend_from_slice(values);
            }
        }
    }
    [&hash_bytes64(&out).to_le_bytes()[..], &out].concat()
}

struct Reader<'a>(&'a [u8]);
impl<'a> Reader<'a> {
    fn bytes(&mut self, count: usize) -> Option<&'a [u8]> {
        let (taken, rest) = self.0.split_at_checked(count)?;
        self.0 = rest;
        Some(taken)
    }
    fn pod<T: Pod>(&mut self) -> Option<T> {
        self.bytes(size_of::<T>()).map(pod_read_unaligned)
    }
}

/// The tiles whose triangles are still the same; none when the file cannot be used.
pub(crate) fn restore(
    bytes: &[u8],
    config: &NavigationMeshConfig,
    grid: &BTreeMap<TileKey, Vec<Triangle>>,
) -> BTreeMap<TileKey, Arc<Tile>> {
    let mut reader = Reader(bytes);
    let checksum = reader.pod::<u64>();
    let content = reader.0;
    let is_usable = reader.pod() == Some(Header::new(config));
    if !is_usable {
        log::warn!(
            "The cooked navigation mesh is of another version or for other agent settings; baking it again"
        );
        return BTreeMap::new();
    }
    let read = (checksum == Some(hash_bytes64(content)))
        .then(|| read_tiles(reader, config, grid))
        .flatten();
    read.unwrap_or_else(|| {
        log::warn!("The cooked navigation mesh is damaged; baking it again");
        BTreeMap::new()
    })
}

fn read_tiles(
    mut reader: Reader,
    config: &NavigationMeshConfig,
    grid: &BTreeMap<TileKey, Vec<Triangle>>,
) -> Option<BTreeMap<TileKey, Arc<Tile>>> {
    let mut tiles = BTreeMap::new();
    while !reader.0.is_empty() {
        let record: TileRecord = reader.pod()?;
        let key = (record.x, record.z);
        let data = reader.bytes(usize::try_from(record.data_size).ok()?)?;
        let layers = read_layers(&mut reader, record.layer_count, config)?;
        let Some(triangles) = grid
            .get(&key)
            .filter(|triangles| hash_of(triangles) == record.triangles_hash)
        else {
            continue;
        };
        let tile = Tile {
            triangles: triangles.clone(),
            baked: if data.is_empty() {
                None
            } else {
                Some(read_baked(key, data)?)
            },
            cooked_layers: (!layers.is_empty()).then(|| Arc::new(layers)),
        };
        if tiles.insert(key, Arc::new(tile)).is_some() {
            return None;
        }
    }
    Some(tiles)
}

fn read_baked(key: TileKey, data: &[u8]) -> Option<BakedTile> {
    use navmesh_rs::detour::NAVMESH_MAGIC;
    let [magic, version, x, z, layer, _user_id, polygon_count] = Reader(data).pod::<[i32; 7]>()?;
    let fits = magic == NAVMESH_MAGIC
        && version == NAVMESH_VERSION
        && (x, z) == key
        && layer == 0
        && polygon_count > 0;
    fits.then(|| BakedTile {
        data: data.to_vec(),
        polygon_count,
    })
}

fn read_layers(
    reader: &mut Reader,
    count: u64,
    config: &NavigationMeshConfig,
) -> Option<Vec<HeightLayer>> {
    if count > MAX_TILES as u64 {
        return None;
    }
    let cells = usize::try_from(config.tile_size_cells).ok()?.pow(2);
    let mut layers = Vec::new();
    for _ in 0..count {
        let LayerRecord { low, high } = reader.pod()?;
        layers.push(HeightLayer {
            low,
            high,
            heights: reader.bytes(cells)?.to_vec(),
            areas: reader.bytes(cells)?.to_vec(),
            connections: reader.bytes(cells)?.to_vec(),
        });
    }
    Some(layers)
}
