//! Where an agent can walk: tiles made from triangles, and paths over them.

use std::collections::BTreeMap;
use std::io::Read;
use std::sync::{Arc, OnceLock, Weak};

use bytemuck::{cast_slice, pod_read_unaligned};
use flate2::Compression;
use flate2::read::{DeflateDecoder, DeflateEncoder};
use log::warn;
use navmesh_rs::detour::{
    DefaultFilter, NULL_LINK, NavMesh, NavMeshParams, NavMeshQuery, PolyRef,
    STRAIGHTPATH_ALL_CROSSINGS, Status,
};
use plana_core::angle::Degrees;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::Vec3;
use rayon::iter::ParallelIterator;
use rayon::slice::ParallelSlice;

use super::cooked::{CookedTiles, Square};
use super::tiles::{self, BakedTile, HeightLayer};

pub type Triangle = [Vec3; 3];
/// Column and row of a tile in the endless grid.
pub(crate) type TileKey = (i32, i32);

/// Cells across the agent's radius.
pub(crate) const RADIUS_CELLS: i32 = 3;
/// Cells that a tile knows beyond its edges, so that it fits its neighbors.
pub(crate) const BORDER_CELLS: i32 = RADIUS_CELLS + 3;
pub(crate) const MAX_TILES: usize = 1 << 16;
/// Detour's numbers for the nodes of a search have 16 bits.
const MAX_QUERY_NODES: usize = 65_535;
/// A polygon at the edge of its tile is a node of its own for each side a way comes from.
const NODES_PER_POLYGON: usize = 2;
/// Enough for most ways. A search writes over all that it may use before it begins, which takes longer than a short way.
const FEW_NODES: usize = 2048;
const STRAIGHT_CORNER_TOLERANCE_M: f32 = 0.001;

/// A box that blocks walking.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ObstacleBox {
    pub center: Vec3,
    pub half_extents: Vec3,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct NavigationMeshConfig {
    pub agent_radius_m: f32,
    pub agent_height_m: f32,
    pub agent_climb_m: f32,
    pub max_slope: Degrees,
    pub cell_height_m: f32,
    pub tile_size_cells: i32,
}

impl Default for NavigationMeshConfig {
    fn default() -> Self {
        Self {
            agent_radius_m: 0.35,
            agent_height_m: 1.8,
            agent_climb_m: 0.4,
            max_slope: Degrees(45.0),
            cell_height_m: 0.1,
            tile_size_cells: 64,
        }
    }
}

impl NavigationMeshConfig {
    pub(crate) fn cell_size_m(&self) -> f32 {
        self.agent_radius_m / RADIUS_CELLS as f32
    }
    pub(crate) fn tile_size_m(&self) -> f32 {
        self.cell_size_m() * self.tile_size_cells as f32
    }
}

/// Where unchanged tiles come from instead of being baked again.
#[derive(Clone, Copy)]
pub enum Reuse<'a> {
    Nothing,
    Mesh(&'a NavigationMesh),
    Cooked(&'a CookedTiles),
}

/// How many threads bake.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Haste {
    GameWaits,
    /// Half of them stay free for the game.
    BesideTheGame,
}

#[derive(Debug, Default)]
pub(crate) struct Tile {
    pub triangles: Vec<Triangle>,
    /// The triangles, for a mesh that is kept.
    pub packed: OnceLock<Arc<[u8]>>,
    /// Without obstacles; `None` when nothing in it is walkable.
    pub baked: Option<BakedTile>,
    pub cooked_layers: Option<Arc<Vec<HeightLayer>>>,
    pub is_from_file: bool,
}

fn pack(triangles: &[Triangle]) -> Vec<u8> {
    let mut packed = Vec::new();
    let mut encoder = DeflateEncoder::new(cast_slice(triangles), Compression::fast());
    let done = encoder.read_to_end(&mut packed);
    done.expect("memory can be read");
    packed
}
fn unpack(packed: &[u8]) -> Vec<Triangle> {
    let mut bytes = Vec::new();
    let done = DeflateDecoder::new(packed).read_to_end(&mut bytes);
    done.expect("this is what was packed");
    let (triangles, _) = bytes.as_chunks::<{ size_of::<Triangle>() }>();
    let triangles = triangles.iter();
    triangles.map(|it| pod_read_unaligned(it)).collect()
}

#[derive(Debug)]
struct KeptTile {
    triangles: Arc<[u8]>,
    baked: Kept,
}
#[derive(Debug)]
enum Kept {
    Whole(Arc<Tile>),
    /// Read again once nobody has it.
    InFile(Weak<Tile>),
}

/// What it takes to make a mesh again, in little memory.
#[derive(Debug)]
pub(crate) struct KeptMesh {
    config: NavigationMeshConfig,
    cooked: Option<CookedTiles>,
    tiles: BTreeMap<TileKey, KeptTile>,
    obstacles: Vec<ObstacleBox>,
    carved: BTreeMap<TileKey, Arc<CarvedTile>>,
}

impl KeptMesh {
    pub fn new(parts: &MeshParts, cooked: Option<CookedTiles>) -> Self {
        let keep = |(&key, tile): (&TileKey, &Arc<Tile>)| {
            let baked = if tile.is_from_file && cooked.is_some() {
                Kept::InFile(Arc::downgrade(tile))
            } else {
                Kept::Whole(tile.clone())
            };
            let triangles = tile.packed.get_or_init(|| pack(&tile.triangles).into());
            let triangles = triangles.clone();
            (key, KeptTile { triangles, baked })
        };
        Self {
            config: parts.config,
            tiles: parts.tiles.iter().map(keep).collect(),
            cooked,
            obstacles: parts.obstacles.clone(),
            carved: parts.carved.clone(),
        }
    }

    pub fn open(&self) -> Result<NavigationMesh> {
        let mut known = Tiles::new();
        let mut gone = Grid::new();
        for (&key, kept) in &self.tiles {
            let baked = match &kept.baked {
                Kept::Whole(tile) => Some(tile.clone()),
                Kept::InFile(tile) => tile.upgrade(),
            };
            match baked {
                Some(tile) => drop(known.insert(key, tile)),
                None => drop(gone.insert(key, unpack(&kept.triangles))),
            }
        }
        let cooked = self.cooked.as_ref();
        let read = cooked.map(|cooked| cooked.restore(&self.config, gone.iter()));
        let read = read.unwrap_or_default();
        // The files can be others by now.
        let (mut tiles, rebuilt_tile_count) =
            make_tiles(gone, &[&read], &self.config, Haste::GameWaits)?;
        tiles.append(&mut known);
        NavigationMesh::open(Arc::new(MeshParts {
            config: self.config,
            tiles,
            obstacles: self.obstacles.clone(),
            carved: self.carved.clone(),
            rebuilt_tile_count,
        }))
    }

    /// Whether both are made of the same triangles, obstacles aside.
    pub fn has_static_tiles_of(&self, other: &Self) -> bool {
        let same = |a: &KeptTile, b: &KeptTile| {
            Arc::ptr_eq(&a.triangles, &b.triangles) || a.triangles == b.triangles
        };
        self.tiles.len() == other.tiles.len()
            && (self.tiles.iter().zip(&other.tiles))
                .all(|((key, tile), (other_key, other))| key == other_key && same(tile, other))
    }
}

/// A tile with obstacles cut out.
#[derive(Debug)]
struct CarvedTile {
    layers: Arc<Vec<HeightLayer>>,
    boxes: Vec<ObstacleBox>,
    baked: Vec<BakedTile>,
}

pub(crate) type Tiles = BTreeMap<TileKey, Arc<Tile>>;
/// The triangles that each tile sees, those in its border included.
pub(crate) type Grid = BTreeMap<TileKey, Vec<Triangle>>;

/// What a mesh is made of. The tiles are shared with the meshes before and after it, so it is small, and the same parts
/// always make the same mesh.
#[derive(Debug)]
pub(crate) struct MeshParts {
    config: NavigationMeshConfig,
    tiles: Tiles,
    obstacles: Vec<ObstacleBox>,
    carved: BTreeMap<TileKey, Arc<CarvedTile>>,
    rebuilt_tile_count: usize,
}

#[derive(Debug)]
pub struct NavigationMesh {
    parts: Arc<MeshParts>,
    mesh: NavMesh,
    tile_count: usize,
    polygon_count: usize,
    islands: OnceLock<Islands>,
}

/// Which polygons are joined by any way at all.
#[derive(Debug)]
struct Islands {
    first_of_tile: Vec<u32>,
    of_polygon: Vec<u32>,
}

impl Islands {
    fn of(mesh: &NavMesh) -> Self {
        let mut count = 0;
        let first_of_tile = (0..mesh.max_tiles() as usize).map(|index| {
            let first = count;
            count += mesh.tile(index).map_or(0, |tile| tile.polys.len() as u32);
            first
        });
        let mut islands = Self {
            first_of_tile: first_of_tile.collect(),
            of_polygon: Vec::new(),
        };
        islands.of_polygon = (0..count).collect();
        for (index, &first) in islands.first_of_tile.clone().iter().enumerate() {
            let Some(tile) = mesh.tile(index) else {
                continue;
            };
            for (polygon, from) in tile.polys.iter().zip(first..) {
                let mut next = polygon.first_link;
                while next != NULL_LINK {
                    let link = &tile.links[next as usize];
                    next = link.next;
                    let from = islands.island_of(from);
                    let to = islands.island_of(islands.index_of(mesh, link.r#ref));
                    islands.of_polygon[from.max(to) as usize] = from.min(to);
                }
            }
        }
        for polygon in 0..count {
            // The first polygon of an island comes before the others.
            let island = islands.of_polygon[polygon as usize];
            islands.of_polygon[polygon as usize] = islands.of_polygon[island as usize];
        }
        islands
    }

    fn index_of(&self, mesh: &NavMesh, polygon: PolyRef) -> u32 {
        let (_, tile, polygon) = mesh.decode_poly_id(polygon);
        self.first_of_tile[tile as usize] + polygon
    }

    fn island_of(&mut self, mut polygon: u32) -> u32 {
        while self.of_polygon[polygon as usize] != polygon {
            let nearer = self.of_polygon[self.of_polygon[polygon as usize] as usize];
            self.of_polygon[polygon as usize] = nearer;
            polygon = nearer;
        }
        polygon
    }

    fn are_joined(&self, mesh: &NavMesh, a: PolyRef, b: PolyRef) -> bool {
        let island = |polygon| self.of_polygon[self.index_of(mesh, polygon) as usize];
        island(a) == island(b)
    }
}

pub(crate) fn internal(what: &str) -> impl Fn(navmesh_rs::Error) -> Error {
    move |error| {
        Error::new(
            ErrorCode::Internal,
            format!("navigation mesh: {what}: {error}"),
        )
    }
}

fn unsupported(what: &str) -> Error {
    Error::new(ErrorCode::Unsupported, format!("navigation mesh: {what}"))
}

pub(crate) fn partition(
    triangles: &[Triangle],
    config: &NavigationMeshConfig,
    extent: &Extent,
) -> Result<Grid> {
    const MAX_TILE_COORDINATE: f32 = 1_000_000.0;
    let size = config.tile_size_m();
    let border = Vec3::splat(config.cell_size_m() * BORDER_CELLS as f32);
    let mut grid = Grid::new();
    let (first, last) = extent.corners(size);
    for &triangle in triangles {
        if !triangle.iter().all(|corner| corner.is_finite()) {
            return Err(unsupported("a corner is not finite"));
        }
        let [a, b, c] = triangle;
        let low = a.min(b.min(c)) - border;
        let high = a.max(b.max(c)) + border;
        let in_range = |value: f32| (value / size).abs() < MAX_TILE_COORDINATE;
        if ![low.x, high.x, low.z, high.z].into_iter().all(in_range) {
            return Err(unsupported("tile coordinate out of range"));
        }
        let index = |value: f32| (value / size).floor() as i32;
        for z in index(low.z).max(first.1)..=index(high.z).min(last.1) {
            for x in index(low.x).max(first.0)..=index(high.x).min(last.0) {
                if !extent.has((x, z), size) {
                    continue;
                }
                grid.entry((x, z)).or_default().push(triangle);
                if grid.len() > MAX_TILES {
                    return Err(unsupported(&format!(
                        "the ground is larger than {MAX_TILES} tiles of {size:.1} m by {size:.1} m"
                    )));
                }
            }
        }
    }
    Ok(grid)
}

/// The obstacles that touch the tile, grown by the size of the agent.
pub(crate) fn boxes_at(
    (x, z): TileKey,
    config: &NavigationMeshConfig,
    boxes: &[ObstacleBox],
) -> Vec<ObstacleBox> {
    let size = config.tile_size_m();
    let (low_x, low_z) = (x as f32 * size, z as f32 * size);
    let half_height = config.agent_height_m * 0.5;
    let grown_by = Vec3::new(config.agent_radius_m, half_height, config.agent_radius_m);
    let grown = boxes.iter().map(|blocked| ObstacleBox {
        center: blocked.center - Vec3::new(0.0, half_height, 0.0),
        half_extents: blocked.half_extents + grown_by,
    });
    grown
        .filter(|blocked| {
            let low = blocked.center - blocked.half_extents;
            let high = blocked.center + blocked.half_extents;
            high.x >= low_x && low.x <= low_x + size && high.z >= low_z && low.z <= low_z + size
        })
        .collect()
}

/// A polygon and a point on it.
type OnMesh = (PolyRef, [f32; 3]);

#[derive(Clone, Copy, PartialEq, Eq)]
enum WayEnd {
    Exact,
    NearestThatCanBeReached,
}

/// Of the ground that a way tells.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Heights {
    AtCorners,
    AllAlong,
}

fn find_nearest_within(query: &NavMeshQuery, point: Vec3, reach: Vec3) -> Option<OnMesh> {
    let filter = DefaultFilter::default();
    let found = query.find_nearest_poly(&point.to_array(), &reach.to_array(), &filter);
    let (polygon, nearest, _) = found.ok()?;
    (polygon != 0).then_some((polygon, nearest))
}

/// Whether the way from `before` to `after` stays straight at `corner`, seen from above.
fn is_straight_through(before: Vec3, corner: Vec3, after: Vec3) -> bool {
    let (span_x, span_z) = (after.x - before.x, after.z - before.z);
    let (offset_x, offset_z) = (corner.x - before.x, corner.z - before.z);
    let parallelogram_area = span_x * offset_z - span_z * offset_x;
    parallelogram_area.abs()
        <= STRAIGHT_CORNER_TOLERANCE_M * (span_x * span_x + span_z * span_z).sqrt()
}

/// So near to these places, seen from above.
#[derive(Clone, Debug)]
pub(crate) struct MeshArea {
    pub around: Vec<(Vec3, f32)>,
}

/// Which tiles are made.
#[derive(Clone, Debug)]
pub(crate) enum Extent {
    Everywhere,
    Near(MeshArea),
    Square(Square),
}
impl Extent {
    /// The first and the last tile that can be among them.
    fn corners(&self, tile_size_m: f32) -> (TileKey, TileKey) {
        match self {
            Self::Everywhere => ((i32::MIN, i32::MIN), (i32::MAX, i32::MAX)),
            Self::Near(area) => {
                let index = |value: f32| (value / tile_size_m).floor() as i32;
                let corner = |side: f32, choose: fn(i32, i32) -> i32| {
                    let places = area.around.iter();
                    let tiles = places.map(|(place, reach_m)| {
                        let to_side = side * reach_m;
                        (index(place.x + to_side), index(place.z + to_side))
                    });
                    tiles.reduce(|a, b| (choose(a.0, b.0), choose(a.1, b.1)))
                };
                let first = corner(-1.0, i32::min);
                first
                    .zip(corner(1.0, i32::max))
                    .unwrap_or(((0, 0), (-1, -1)))
            }
            Self::Square(square) => square.corners(),
        }
    }

    fn has(&self, (x, z): TileKey, tile_size_m: f32) -> bool {
        let Self::Near(area) = self else {
            return true;
        };
        let middle = |index: i32| (index as f32 + 0.5) * tile_size_m;
        let (x, z) = (middle(x), middle(z));
        let mut around = area.around.iter();
        around.any(|(place, reach_m)| (place.x - x).hypot(place.z - z) <= *reach_m)
    }
}

/// Bakes the tiles of the grid that are not among the known ones. Also returns how many it baked.
pub(crate) fn make_tiles(
    grid: Grid,
    known: &[&Tiles],
    config: &NavigationMeshConfig,
    haste: Haste,
) -> Result<(Tiles, usize)> {
    let mut tiles = Tiles::new();
    let mut dirty = Vec::new();
    for (key, triangles) in grid {
        let mut known = known.iter().filter_map(|known| known.get(&key));
        match known.find(|tile| tile.triangles == triangles) {
            Some(tile) => {
                tiles.insert(key, tile.clone());
            }
            None => dirty.push((key, triangles)),
        }
    }
    let tiles_at_a_time = match haste {
        Haste::GameWaits => 1,
        Haste::BesideTheGame => {
            let thread_count = rayon::current_num_threads();
            dirty.len().div_ceil(thread_count).max(1)
        }
    };
    let baked: Vec<_> = dirty
        .par_chunks(tiles_at_a_time)
        .flat_map_iter(|some| {
            let some = some.iter();
            some.map(|(key, triangles)| tiles::bake(*key, triangles, config))
        })
        .collect::<Result<_>>()?;
    let baked_count = baked.len();
    for ((key, triangles), baked) in dirty.into_iter().zip(baked) {
        let tile = Tile {
            triangles,
            packed: OnceLock::new(),
            baked,
            cooked_layers: None,
            is_from_file: false,
        };
        tiles.insert(key, Arc::new(tile));
    }
    Ok((tiles, baked_count))
}

pub(crate) struct MeshBuild<'a> {
    pub config: NavigationMeshConfig,
    pub previous: Option<&'a MeshParts>,
    pub cooked: Option<&'a CookedTiles>,
    pub extent: Extent,
    pub haste: Haste,
}

impl MeshBuild<'_> {
    pub fn run(self, triangles: &[Triangle]) -> Result<NavigationMesh> {
        let config = self.config;
        let sizes_are_valid = config.agent_radius_m > 0.0 && config.cell_height_m > 0.0;
        if triangles.is_empty()
            || !(16..=1024).contains(&config.tile_size_cells)
            || !sizes_are_valid
        {
            bail!("navigation mesh: expected triangles and valid grid settings");
        }
        let grid = partition(triangles, &config, &self.extent)?;
        let nothing = Tiles::new();
        let previous = self.previous.filter(|mesh| mesh.config == config);
        let previous = previous.map_or(&nothing, |mesh| &mesh.tiles);
        let cooked = self.cooked.map(|cooked| {
            let is_new = |(key, triangles): &(&TileKey, &Vec<Triangle>)| {
                let old = previous.get(key);
                old.is_none_or(|old| old.triangles != **triangles)
            };
            cooked.restore(&config, grid.iter().filter(is_new))
        });
        let cooked = cooked.unwrap_or_default();
        let (tiles, rebuilt_tile_count) =
            make_tiles(grid, &[previous, &cooked], &config, self.haste)?;
        NavigationMesh::open(Arc::new(MeshParts {
            config,
            tiles,
            obstacles: Vec::new(),
            carved: BTreeMap::new(),
            rebuilt_tile_count,
        }))
    }
}

impl MeshParts {
    pub fn obstacles(&self) -> &[ObstacleBox] {
        &self.obstacles
    }
}

impl NavigationMesh {
    /// Fails with `InvalidData` when nothing among the triangles is walkable.
    pub fn build(
        triangles: &[Triangle],
        config: NavigationMeshConfig,
        reuse: Reuse,
    ) -> Result<Self> {
        let (previous, cooked) = match reuse {
            Reuse::Nothing => (None, None),
            Reuse::Mesh(mesh) => (Some(&*mesh.parts), None),
            Reuse::Cooked(cooked) => (None, Some(cooked)),
        };
        let build = MeshBuild {
            config,
            previous,
            cooked,
            extent: Extent::Everywhere,
            haste: Haste::GameWaits,
        };
        build.run(triangles)
    }

    pub(crate) fn open(parts: Arc<MeshParts>) -> Result<Self> {
        let MeshParts {
            config,
            tiles,
            carved,
            ..
        } = &*parts;
        let active: Vec<&BakedTile> = tiles
            .iter()
            .flat_map(|(key, tile)| match carved.get(key) {
                Some(carved) => carved.baked.as_slice(),
                None => tile.baked.as_slice(),
            })
            .collect();
        if active.is_empty() && carved.is_empty() {
            bail!("navigation mesh: nothing among the triangles is walkable");
        }
        if active.len() > MAX_TILES {
            return Err(unsupported("too many layers"));
        }
        let most_polygons = active.iter().map(|tile| tile.polygon_count).max();
        let mut mesh = NavMesh::new(&NavMeshParams {
            tile_width: config.tile_size_m(),
            tile_height: config.tile_size_m(),
            max_tiles: active.len().max(1) as i32,
            max_polys: most_polygons.unwrap_or(1),
            ..Default::default()
        })
        .map_err(internal("the tile grid could not be made"))?;
        for tile in &active {
            mesh.add_tile(tile.data.clone())
                .map_err(internal("a tile could not be added"))?;
        }
        let polygons = active.iter().map(|tile| tile.polygon_count as usize);
        Ok(Self {
            islands: OnceLock::new(),
            tile_count: active.len(),
            polygon_count: polygons.sum(),
            mesh,
            parts,
        })
    }

    pub(crate) fn parts(&self) -> &Arc<MeshParts> {
        &self.parts
    }

    /// Made ahead beside the game, so that no tick has to.
    pub(crate) fn find_islands(&self) {
        self.islands();
    }
    fn islands(&self) -> &Islands {
        self.islands.get_or_init(|| Islands::of(&self.mesh))
    }

    pub fn has_obstacles(&self, boxes: &[ObstacleBox]) -> bool {
        self.parts.obstacles == boxes
    }

    /// The same level with these obstacles instead of those it has; only the tiles they touch change.
    pub fn with_obstacles(&self, boxes: Vec<ObstacleBox>) -> Result<Self> {
        let mut carved = BTreeMap::new();
        let mut rebuilt = 0;
        for (&key, tile) in &self.parts.tiles {
            if tile.baked.is_none() {
                continue;
            }
            let nearby = boxes_at(key, &self.parts.config, &boxes);
            let old = self.parts.carved.get(&key);
            if nearby.is_empty() {
                rebuilt += usize::from(old.is_some());
                continue;
            }
            if let Some(old) = old.filter(|old| old.boxes == nearby) {
                carved.insert(key, old.clone());
                continue;
            }
            let layers = match old.map(|old| &old.layers).or(tile.cooked_layers.as_ref()) {
                Some(layers) => layers.clone(),
                None => Arc::new(tiles::make_layers(
                    key,
                    &tile.triangles,
                    &self.parts.config,
                )?),
            };
            let mut baked = Vec::new();
            for (index, layer) in layers.iter().enumerate() {
                baked.extend(tiles::carve(
                    key,
                    index,
                    layer,
                    &nearby,
                    &self.parts.config,
                )?);
            }
            carved.insert(
                key,
                Arc::new(CarvedTile {
                    layers,
                    boxes: nearby,
                    baked,
                }),
            );
            rebuilt += 1;
        }
        Self::open(Arc::new(MeshParts {
            config: self.parts.config,
            tiles: self.parts.tiles.clone(),
            obstacles: boxes,
            carved,
            rebuilt_tile_count: rebuilt,
        }))
    }

    fn find_nearest(&self, query: &NavMeshQuery, point: Vec3) -> Option<OnMesh> {
        let reach_m = self.parts.config.agent_radius_m * 2.0;
        let reach = Vec3::new(reach_m, self.parts.config.agent_height_m, reach_m);
        find_nearest_within(query, point, reach)
    }

    /// The nearest place that can be reached from the polygon.
    fn find_nearest_joined_to(
        &self,
        query: &NavMeshQuery,
        from: PolyRef,
        point: Vec3,
        reach: Vec3,
    ) -> Option<OnMesh> {
        let at = point.to_array();
        let mut nearest = None;
        let mut nearest_m = f32::INFINITY;
        let filter = DefaultFilter::default();
        let found = query.query_polygons_with(&at, &reach.to_array(), &filter, &mut |_, _, it| {
            if self.islands().are_joined(&self.mesh, from, it)
                && let Ok((place, _)) = query.closest_point_on_poly(it, &at)
                && Vec3::from_array(place).distance(point) < nearest_m
            {
                nearest_m = Vec3::from_array(place).distance(point);
                nearest = Some((it, place));
            }
        });
        found.ok()?;
        nearest
    }

    /// The corners of the shortest way, both ends included; empty when no way leads there.
    pub fn find_path(&self, from: Vec3, to: Vec3) -> Vec<Vec3> {
        self.find_way(from, to, Heights::AtCorners)
    }

    pub(crate) fn find_way(&self, from: Vec3, to: Vec3, heights: Heights) -> Vec<Vec3> {
        let find = || {
            let query = self.new_query()?;
            let start = self.find_nearest(&query, from)?;
            let end = self.find_nearest(&query, to)?;
            self.connect(query, start, end, (WayEnd::Exact, heights))
        };
        find().unwrap_or_default()
    }

    /// For a destination past the ground that the mesh knows: the way to about where a straight line there leaves it.
    pub(crate) fn find_way_toward(&self, from: Vec3, to: Vec3, heights: Heights) -> Vec<Vec3> {
        const ANY_HEIGHT_M: f32 = 1000.0;
        let size = self.parts.config.tile_size_m();
        let find = || {
            let query = self.new_query()?;
            let start = self.find_nearest(&query, from)?;
            let offset = to - from;
            let step_count = (offset.x.hypot(offset.z) / size)
                .ceil()
                .min(MAX_TILES as f32);
            let mut on_line = (0..step_count as i32)
                .rev()
                .map(|step| from + offset * (step as f32 / step_count));
            let end = on_line.find_map(|at| {
                let tile = self.parts.tiles.get(&self.tile_at(at))?;
                tile.baked.as_ref()?;
                let end = find_nearest_within(&query, at, Vec3::new(size, ANY_HEIGHT_M, size))?;
                Some((at, end))
            });
            let (at, mut end) = end?;
            // A search for a way that does not exist would look at all that can be reached.
            if self.most_nodes() > FEW_NODES
                && !self.islands().are_joined(&self.mesh, start.0, end.0)
            {
                let farthest_m = offset.x.hypot(offset.z) + size;
                let wider = |reach_m: &f32| Some(reach_m * 2.0);
                let mut reaches = std::iter::successors(Some(size), wider)
                    .take_while(|reach_m| *reach_m < 2.0 * farthest_m);
                end = reaches.find_map(|reach_m| {
                    let reach = Vec3::new(reach_m, ANY_HEIGHT_M, reach_m);
                    self.find_nearest_joined_to(&query, start.0, at, reach)
                })?;
            }
            self.connect(
                query,
                start,
                end,
                (WayEnd::NearestThatCanBeReached, heights),
            )
        };
        find().unwrap_or_default()
    }

    fn tile_at(&self, point: Vec3) -> TileKey {
        let index = |value: f32| (value / self.parts.config.tile_size_m()).floor() as i32;
        (index(point.x), index(point.z))
    }
    /// Whether anything solid is at that place on the map, walkable or not.
    pub(crate) fn has_ground_at(&self, point: Vec3) -> bool {
        self.parts.tiles.contains_key(&self.tile_at(point))
    }

    fn most_nodes(&self) -> usize {
        (self.polygon_count * NODES_PER_POLYGON).clamp(1, MAX_QUERY_NODES)
    }
    fn new_query(&self) -> Option<NavMeshQuery<'_>> {
        self.new_query_with(self.most_nodes().min(FEW_NODES))
    }
    fn new_query_with(&self, nodes: usize) -> Option<NavMeshQuery<'_>> {
        NavMeshQuery::new(&self.mesh, nodes).ok()
    }

    fn connect<'a>(
        &'a self,
        mut query: NavMeshQuery<'a>,
        (start, start_point): OnMesh,
        (end, mut end_point): OnMesh,
        (way_end, heights): (WayEnd, Heights),
    ) -> Option<Vec<Vec3>> {
        let nodes = self.most_nodes();
        let mut corridor = Vec::new();
        let mut search = |query: &mut NavMeshQuery| {
            let filter = DefaultFilter::default();
            let (from, to) = (&start_point, &end_point);
            query.find_path(start, end, from, to, &filter, &mut corridor, nodes)
        };
        let mut status = search(&mut query).ok()?;
        if nodes > FEW_NODES && status.has_detail(Status::OUT_OF_NODES) {
            // A search for a way that does not exist would look at all that can be reached.
            if way_end == WayEnd::Exact && !self.islands().are_joined(&self.mesh, start, end) {
                return None;
            }
            query = self.new_query_with(nodes)?;
            status = search(&mut query).ok()?;
        }
        let &last = corridor.last()?;
        if last != end {
            if status.has_detail(Status::OUT_OF_NODES) {
                warn!(
                    "navigation mesh: gave up looking for a way after {nodes} of {} polygons",
                    self.polygon_count
                );
            }
            if way_end == WayEnd::Exact {
                return None;
            }
            (end_point, _) = query.closest_point_on_poly(last, &end_point).ok()?;
        }
        let mut corners = Vec::new();
        let (most_corners, options) = match heights {
            Heights::AtCorners => (corridor.len() + 2, 0),
            Heights::AllAlong => (2 * corridor.len() + 2, STRAIGHTPATH_ALL_CROSSINGS),
        };
        query
            .find_straight_path(
                &start_point,
                &end_point,
                &corridor,
                &mut corners,
                most_corners,
                options,
            )
            .ok()?;
        let mut path = Vec::<Vec3>::with_capacity(corners.len());
        for corner in corners {
            let [x, y, z] = corner.pos;
            let point = Vec3::new(x, y, z);
            if let [.., before, last] = path.as_mut_slice()
                && is_straight_through(*before, *last, point)
                && heights == Heights::AtCorners
            {
                *last = point;
            } else {
                path.push(point);
            }
        }
        Some(path)
    }

    pub fn find_nearest_point(&self, point: Vec3) -> Option<Vec3> {
        let query = NavMeshQuery::new(&self.mesh, 1).ok()?;
        let (_, [x, y, z]) = self.find_nearest(&query, point)?;
        Some(Vec3::new(x, y, z))
    }

    /// Walkable tiles; one with floors above each other can count more than once while obstacles touch it.
    pub fn tile_count(&self) -> usize {
        self.tile_count
    }
    /// How many tiles were made anew instead of taken over.
    pub fn rebuilt_tile_count(&self) -> usize {
        self.parts.rebuilt_tile_count
    }
    pub fn polygon_count(&self) -> usize {
        self.polygon_count
    }
}
