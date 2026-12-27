//! Makes one tile: triangles to polygons, and to height layers from which obstacles are cut.

use bytemuck::cast_slice;
use navmesh_rs::Workspace;
use navmesh_rs::detour::{NavMeshCreateParams, create_nav_mesh_data};
use navmesh_rs::recast::{
    self, CONTOUR_TESS_WALL_EDGES, CompactHeightfield, ContourSet, Heightfield,
    HeightfieldLayerSet, PolyMesh, PolyMeshDetail, WALKABLE_AREA,
};
use navmesh_rs::tilecache::{self, LayerHeader, ObstacleShape, RawCompressor};
use plana_core::error::{Error, ErrorCode, Result};

use crate::navigation_mesh::{
    BORDER_CELLS, NavigationMeshConfig, ObstacleBox, RADIUS_CELLS, TileKey, Triangle, internal,
};

const WALKABLE_FLAG: u16 = 1;
const MIN_REGION_CELLS: i32 = 8 * 8;
const MERGE_REGION_CELLS: i32 = 20 * 20;
const MAX_EDGE_LENGTH_M: f32 = 12.0;
const MAX_SIMPLIFICATION_ERROR_CELLS: f32 = 1.3;
const MAX_VERTICES_PER_POLYGON: i32 = 6;
const DETAIL_SAMPLE_DISTANCE_CELLS: f32 = 6.0;
const DETAIL_SAMPLE_MAX_ERROR_CELLS: f32 = 1.0;

#[derive(Debug)]
pub(crate) struct BakedTile {
    pub data: Vec<u8>,
    pub polygon_count: i32,
}

/// One floor of a tile, a value per cell in each list.
#[derive(Debug)]
pub(crate) struct HeightLayer {
    pub low: [f32; 3],
    pub high: [f32; 3],
    pub heights: Vec<u8>,
    pub areas: Vec<u8>,
    pub connections: Vec<u8>,
}

fn height_cells(config: &NavigationMeshConfig) -> i32 {
    (config.agent_height_m / config.cell_height_m).ceil() as i32
}
fn climb_cells(config: &NavigationMeshConfig) -> i32 {
    (config.agent_climb_m / config.cell_height_m).floor() as i32
}

/// The cells an agent can stand on, kept off the walls by its radius.
fn rasterize(
    workspace: &mut Workspace,
    (x, z): TileKey,
    triangles: &[Triangle],
    config: &NavigationMeshConfig,
) -> std::result::Result<CompactHeightfield, navmesh_rs::Error> {
    let vertices: &[f32] = cast_slice(triangles);
    let indices: Vec<i32> = (0..triangles.len() as i32 * 3).collect();
    let (cell, cell_height) = (config.cell_size_m(), config.cell_height_m);
    let (size, border) = (config.tile_size_m(), BORDER_CELLS as f32 * cell);
    let (low, high) = recast::calc_bounds(vertices);
    let side_cells = config.tile_size_cells + 2 * BORDER_CELLS;
    let mut heightfield = Heightfield::new(
        workspace,
        side_cells,
        side_cells,
        [
            x as f32 * size - border,
            (low[1] / cell_height).floor() * cell_height,
            z as f32 * size - border,
        ],
        [
            (x + 1) as f32 * size + border,
            high[1],
            (z + 1) as f32 * size + border,
        ],
        cell,
        cell_height,
    )?;
    let mut areas = vec![recast::NULL_AREA; triangles.len()];
    let slope = config.max_slope.0;
    recast::mark_walkable_triangles(workspace, slope, vertices, &indices, &mut areas)?;
    let (height, climb) = (height_cells(config), climb_cells(config));
    heightfield.rasterize_triangles(workspace, vertices, &indices, &areas, climb)?;
    heightfield.filter_low_hanging_walkable_obstacles(workspace, climb)?;
    heightfield.filter_ledge_spans(workspace, height, climb)?;
    heightfield.filter_walkable_low_height_spans(workspace, height)?;
    let mut compact = CompactHeightfield::build(workspace, height, climb, &heightfield)?;
    recast::erode_walkable_area(workspace, RADIUS_CELLS, &mut compact)?;
    Ok(compact)
}

fn encode(params: &NavMeshCreateParams, config: &NavigationMeshConfig) -> Result<BakedTile> {
    let data = create_nav_mesh_data(&NavMeshCreateParams {
        walkable_height: config.agent_height_m,
        walkable_radius: config.agent_radius_m,
        walkable_climb: config.agent_climb_m,
        cs: config.cell_size_m(),
        ch: config.cell_height_m,
        build_bv_tree: true,
        ..*params
    })
    .map_err(internal("the data of a tile could not be made"))?;
    Ok(BakedTile {
        data,
        polygon_count: params.poly_count,
    })
}

fn make_polygons(
    key: TileKey,
    triangles: &[Triangle],
    config: &NavigationMeshConfig,
) -> std::result::Result<Option<(PolyMesh, PolyMeshDetail)>, navmesh_rs::Error> {
    let workspace = &mut Workspace::new();
    let mut compact = rasterize(workspace, key, triangles, config)?;
    recast::build_distance_field(workspace, &mut compact)?;
    recast::build_regions(
        workspace,
        &mut compact,
        BORDER_CELLS,
        MIN_REGION_CELLS,
        MERGE_REGION_CELLS,
    )?;
    let contours = ContourSet::build(
        workspace,
        &compact,
        MAX_SIMPLIFICATION_ERROR_CELLS,
        (MAX_EDGE_LENGTH_M / config.cell_size_m()) as i32,
        CONTOUR_TESS_WALL_EDGES,
    )?;
    let polygons = PolyMesh::build(workspace, &contours, MAX_VERTICES_PER_POLYGON)?;
    if polygons.npolys == 0 {
        return Ok(None);
    }
    let detail = PolyMeshDetail::build(
        workspace,
        &polygons,
        &compact,
        DETAIL_SAMPLE_DISTANCE_CELLS * config.cell_size_m(),
        DETAIL_SAMPLE_MAX_ERROR_CELLS * config.cell_height_m,
    )?;
    Ok(Some((polygons, detail)))
}

/// `None` when nothing in the tile is walkable.
pub(crate) fn bake(
    key: TileKey,
    triangles: &[Triangle],
    config: &NavigationMeshConfig,
) -> Result<Option<BakedTile>> {
    let made = make_polygons(key, triangles, config);
    let Some((polygons, detail)) =
        made.map_err(internal("the polygons of a tile could not be made"))?
    else {
        return Ok(None);
    };
    let flag_of = |&area: &u8| {
        if area == WALKABLE_AREA {
            WALKABLE_FLAG
        } else {
            0
        }
    };
    let flags: Vec<u16> = polygons.areas.iter().map(flag_of).collect();
    let params = NavMeshCreateParams {
        tile_x: key.0,
        tile_y: key.1,
        verts: &polygons.verts,
        vert_count: polygons.nverts,
        polys: &polygons.polys,
        poly_areas: &polygons.areas,
        poly_flags: &flags,
        poly_count: polygons.npolys,
        nvp: polygons.nvp,
        detail_meshes: &detail.meshes,
        detail_verts: &detail.verts,
        detail_verts_count: (detail.verts.len() / 3) as i32,
        detail_tris: &detail.tris,
        detail_tri_count: (detail.tris.len() / 4) as i32,
        bmin: polygons.bmin,
        bmax: polygons.bmax,
        ..Default::default()
    };
    encode(&params, config).map(Some)
}

pub(crate) fn make_layers(
    key: TileKey,
    triangles: &[Triangle],
    config: &NavigationMeshConfig,
) -> Result<Vec<HeightLayer>> {
    if config.tile_size_cells > i32::from(u8::MAX) {
        return Err(Error::new(
            ErrorCode::Unsupported,
            "navigation obstacle layers require tiles of at most 255 cells",
        ));
    }
    let workspace = &mut Workspace::new();
    let set = rasterize(workspace, key, triangles, config)
        .and_then(|compact| {
            HeightfieldLayerSet::build(workspace, &compact, BORDER_CELLS, height_cells(config))
        })
        .map_err(internal("the height layers of a tile could not be made"))?;
    let layers = set.layers.into_iter().map(|layer| HeightLayer {
        low: layer.bmin,
        high: layer.bmax,
        heights: layer.heights,
        areas: layer.areas,
        connections: layer.cons,
    });
    Ok(layers.collect())
}

/// `None` when the boxes cover all of the layer.
pub(crate) fn carve(
    key: TileKey,
    index: usize,
    source: &HeightLayer,
    boxes: &[ObstacleBox],
    config: &NavigationMeshConfig,
) -> Result<Option<BakedTile>> {
    let cut = || {
        let workspace = &mut Workspace::new();
        let side_cells = config.tile_size_cells as u8;
        let mut header = LayerHeader::new(side_cells, side_cells);
        (header.bmin, header.bmax) = (source.low, source.high);
        let packed = tilecache::build_layer(
            workspace,
            &RawCompressor,
            &header,
            &source.heights,
            &source.areas,
            &source.connections,
        )?;
        let mut layer = tilecache::decompress_layer(workspace, &RawCompressor, &packed)?;
        for blocked in boxes {
            tilecache::mark_obstacle_area(
                workspace,
                &mut layer,
                config.cell_size_m(),
                config.cell_height_m,
                ObstacleShape::Box {
                    bmin: (blocked.center - blocked.half_extents).to_array(),
                    bmax: (blocked.center + blocked.half_extents).to_array(),
                },
                recast::NULL_AREA,
            )?;
        }
        let climb = climb_cells(config);
        tilecache::build_regions(workspace, &mut layer, climb)?;
        let contours =
            tilecache::build_contours(workspace, &layer, climb, MAX_SIMPLIFICATION_ERROR_CELLS)?;
        tilecache::build_poly_mesh(workspace, &contours)
    };
    let polygons = cut().map_err(internal("obstacles could not be cut out of a tile"))?;
    if polygons.areas.is_empty() {
        return Ok(None);
    }
    let flags = vec![WALKABLE_FLAG; polygons.areas.len()];
    let params = NavMeshCreateParams {
        tile_x: key.0,
        tile_y: key.1,
        tile_layer: index as i32,
        verts: &polygons.verts,
        vert_count: (polygons.verts.len() / 3) as i32,
        polys: &polygons.polys,
        poly_areas: &polygons.areas,
        poly_flags: &flags,
        poly_count: polygons.areas.len() as i32,
        nvp: MAX_VERTICES_PER_POLYGON,
        bmin: source.low,
        bmax: source.high,
        ..Default::default()
    };
    encode(&params, config).map(Some)
}
