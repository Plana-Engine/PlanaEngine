//! The files of tiles that were baked ahead, one for each square of the level. A tile has the hash of its triangles, so
//! that a changed part of the level is baked again.

use std::collections::BTreeMap;
use std::fmt;
use std::io::Read as _;
use std::sync::{Arc, OnceLock};

use bytemuck::{Pod, Zeroable, bytes_of, cast_slice, pod_read_unaligned};
use flate2::Compression;
use flate2::read::{DeflateDecoder, DeflateEncoder};
use navmesh_rs::detour::NAVMESH_VERSION;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::hash::hash_bytes64;
use plana_physics::queries::StandingShapes;
use rayon::iter::{IntoParallelRefIterator, ParallelIterator};

use super::navigation_mesh::{
    BORDER_CELLS, Extent, Haste, MAX_TILES, NavigationMeshConfig, ObstacleBox, Tile, TileKey,
    Tiles, Triangle, boxes_at, make_tiles, partition,
};
use super::tiles::{self, BakedTile, HeightLayer};

/// Along each side.
const TILES_OF_SQUARE: i32 = 16;
/// A level past this size is baked while it is played.
const MAX_SQUARES: usize = (1 << 22) / (TILES_OF_SQUARE * TILES_OF_SQUARE) as usize;

const MAGIC: u32 = u32::from_le_bytes(*b"PNAV");
const VERSION: u32 = 4;
/// Makes a file about seven times smaller. Reading one takes a millisecond or two.
const COMPRESSION: Compression = Compression::new(6);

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

/// Column and row of a square in the endless grid.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub(crate) struct Square(i32, i32);
impl Square {
    fn of((x, z): TileKey) -> Self {
        Self(x.div_euclid(TILES_OF_SQUARE), z.div_euclid(TILES_OF_SQUARE))
    }
    /// Its first and its last tile.
    pub fn corners(self) -> (TileKey, TileKey) {
        let (x, z) = (self.0 * TILES_OF_SQUARE, self.1 * TILES_OF_SQUARE);
        let to_last = TILES_OF_SQUARE - 1;
        ((x, z), (x + to_last, z + to_last))
    }
    fn file_name(self) -> String {
        format!("{}_{}{COOKED_SUFFIX}", self.0, self.1)
    }
}

pub const COOKED_SUFFIX: &str = ".navmesh";

/// The baked tiles of a level: a folder with a file for each square of it.
#[derive(Clone)]
pub struct CookedTiles {
    files: Arc<dyn Files + Send + Sync>,
    folder: String,
}
impl fmt::Debug for CookedTiles {
    fn fmt(&self, formatter: &mut fmt::Formatter) -> fmt::Result {
        write!(formatter, "CookedTiles({})", self.folder)
    }
}

/// What `CookedTiles::cook` did.
#[derive(Clone, Copy, Debug, Default)]
pub struct CookedCount {
    pub tiles: usize,
    /// Those that no file had yet.
    pub baked: usize,
    pub size_bytes: usize,
}

impl CookedCount {
    #[must_use]
    pub fn plus(self, other: Self) -> Self {
        Self {
            tiles: self.tiles + other.tiles,
            baked: self.baked + other.baked,
            size_bytes: self.size_bytes + other.size_bytes,
        }
    }
}

pub type WriteFile<'a> = &'a (dyn Fn(&str, &[u8]) -> Result<()> + Sync);

impl CookedTiles {
    /// The folder ends in a slash. It does not have to be there.
    pub fn new(files: Arc<dyn Files + Send + Sync>, folder: String) -> Self {
        Self { files, folder }
    }

    /// Bakes all tiles of a level that the folder does not have yet.
    /// Returns the paths of all files that the level needs as well.
    pub fn cook_level(
        &self,
        level: &StandingShapes,
        obstacles: &[ObstacleBox],
        write: WriteFile,
    ) -> Result<(CookedCount, Vec<String>)> {
        let config = NavigationMeshConfig::default();
        let border_m = config.cell_size_m() * BORDER_CELLS as f32;
        let size_m = config.tile_size_m() * TILES_OF_SQUARE as f32;
        let Some(shapes) = level.over_squares(size_m, border_m, MAX_SQUARES) else {
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!(
                    "navigation mesh: the ground is larger than {MAX_SQUARES} squares of {size_m:.0} m"
                ),
            ));
        };
        let squares: Vec<_> = shapes.iter().collect();
        let cooked = squares.par_iter().map(|&(&(x, z), shapes)| {
            let triangles = level.triangles_of(shapes);
            self.cook(Square(x, z), &triangles, &config, obstacles, write)
        });
        let total = cooked.try_reduce(CookedCount::default, |a, b| Ok(a.plus(b)))?;
        let paths = squares
            .iter()
            .map(|&(&(x, z), _)| self.path_of(Square(x, z)));
        Ok((total, paths.collect()))
    }

    /// The same for loose triangles.
    pub fn cook_triangles(
        &self,
        triangles: &[Triangle],
        config: &NavigationMeshConfig,
        obstacles: &[ObstacleBox],
        write: WriteFile,
    ) -> Result<()> {
        let grid = partition(triangles, config, &Extent::Everywhere)?;
        let mut squares: Vec<_> = grid.into_keys().map(Square::of).collect();
        squares.sort_unstable();
        squares.dedup();
        for square in squares {
            self.cook(square, triangles, config, obstacles, write)?;
        }
        Ok(())
    }

    fn cook(
        &self,
        square: Square,
        triangles: &[Triangle],
        config: &NavigationMeshConfig,
        obstacles: &[ObstacleBox],
        write: WriteFile,
    ) -> Result<CookedCount> {
        let grid = partition(triangles, config, &Extent::Square(square))?;
        let known = self.restore(config, grid.iter());
        let (mut tiles, baked) = make_tiles(grid, &[&known], config, Haste::GameWaits)?;
        drop(known);
        for (&key, tile) in &mut tiles {
            // Ready for a door that opens and closes.
            let is_carved = tile.baked.is_some() && !boxes_at(key, config, obstacles).is_empty();
            let layers = match &tile.cooked_layers {
                _ if !is_carved => None,
                Some(layers) => Some(layers.clone()),
                None => Some(Arc::new(tiles::make_layers(key, &tile.triangles, config)?)),
            };
            Arc::get_mut(tile)
                .expect("nobody else has it")
                .cooked_layers = layers;
        }
        let bytes = write_tiles(config, &tiles);
        let path = self.path_of(square);
        if self.read(square).as_ref() != Some(&bytes) {
            write(&path, &bytes)?;
        }
        Ok(CookedCount {
            tiles: tiles.len(),
            baked,
            size_bytes: bytes.len(),
        })
    }

    fn path_of(&self, square: Square) -> String {
        format!("{}{}", self.folder, square.file_name())
    }
    fn read(&self, square: Square) -> Option<Vec<u8>> {
        let path = self.path_of(square);
        let file = self.files.exists(&path).then(|| self.files.read(&path));
        file?.ok()
    }

    /// Those of these tiles whose triangles are still the same.
    pub(crate) fn restore<'a>(
        &self,
        config: &NavigationMeshConfig,
        wanted: impl Iterator<Item = (&'a TileKey, &'a Vec<Triangle>)>,
    ) -> Tiles {
        let mut squares: BTreeMap<Square, Wanted> = BTreeMap::new();
        for (&key, triangles) in wanted {
            let square = squares.entry(Square::of(key)).or_default();
            square.insert(key, triangles);
        }
        let mut tiles = Tiles::new();
        for (square, wanted) in squares {
            if let Some(bytes) = self.read(square) {
                tiles.extend(restore(&bytes, config, &wanted));
            }
        }
        tiles
    }
}

type Wanted<'a> = BTreeMap<TileKey, &'a Vec<Triangle>>;

fn write_tiles(config: &NavigationMeshConfig, tiles: &Tiles) -> Vec<u8> {
    let mut out = bytes_of(&Header::new(config)).to_vec();
    for (&(x, z), tile) in tiles {
        let data = tile.baked.as_ref().map_or(&[][..], |baked| &baked.data);
        let layers = tile.cooked_layers.as_deref();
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
    let mut packed = Vec::new();
    let done = DeflateEncoder::new(&out[..], COMPRESSION).read_to_end(&mut packed);
    done.expect("memory can be read");
    [&hash_bytes64(&packed).to_le_bytes()[..], &packed].concat()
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
fn restore(bytes: &[u8], config: &NavigationMeshConfig, wanted: &Wanted) -> Tiles {
    let mut file = Reader(bytes);
    let checksum = file.pod::<u64>();
    let mut content = Vec::new();
    let mut unpack = |packed| DeflateDecoder::new(packed).read_to_end(&mut content);
    let is_whole = checksum == Some(hash_bytes64(file.0)) && unpack(file.0).is_ok();
    let mut reader = Reader(&content);
    if is_whole && reader.pod() != Some(Header::new(config)) {
        log::debug!(
            "The cooked navigation mesh is of another version or for other agent settings; baking it again"
        );
        return Tiles::new();
    }
    let read = is_whole.then(|| read_tiles(reader, config, wanted));
    read.flatten().unwrap_or_else(|| {
        log::warn!("The cooked navigation mesh is damaged; baking it again");
        Tiles::new()
    })
}

fn read_tiles(mut reader: Reader, config: &NavigationMeshConfig, wanted: &Wanted) -> Option<Tiles> {
    let mut tiles = Tiles::new();
    while !reader.0.is_empty() {
        let record: TileRecord = reader.pod()?;
        let key = (record.x, record.z);
        let data = reader.bytes(usize::try_from(record.data_size).ok()?)?;
        let layers = read_layers(&mut reader, record.layer_count, config)?;
        let Some(&triangles) = wanted
            .get(&key)
            .filter(|triangles| hash_of(triangles) == record.triangles_hash)
        else {
            continue;
        };
        let tile = Tile {
            triangles: triangles.clone(),
            packed: OnceLock::new(),
            baked: if data.is_empty() {
                None
            } else {
                Some(read_baked(key, data)?)
            },
            cooked_layers: (!layers.is_empty()).then(|| Arc::new(layers)),
            is_from_file: true,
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
