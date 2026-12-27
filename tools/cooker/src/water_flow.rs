//! Bakes where a river runs over a cooked terrain model: height, depth, velocity and foam per cell, and the mesh of the
//! water surface under <key>/surface. Only the highest ground at each spot counts, so a bridge or an overhang in the
//! terrain model blocks the water.

use std::path::Path;

use bytemuck::{Pod, Zeroable};

use crate::files::{self, CookedFile, path_text};
use crate::format::{self, AssetKind, Chunk, Cooked, chunk};
use crate::mesh::cook_mesh_data;
use crate::terrain_grid::{WaterTerrain, load_cooked_terrain, measure_terrain};
use crate::water_simulation::{
    SettledWaterFlow, WaterFlowSimulation, WaterSource, settle_water_flow,
};
use crate::water_surface::{make_water_surface_mesh, spread_foam};
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::Uuid;

/// Raise it when the same file and terrain give another flow, so that they cook again.
const BAKE_VERSION: u32 = 2;
const MIN_CELLS_FOR_COARSE_START: usize = 10_000;
const MIN_WATER_DEPTH_M: f32 = 0.005; // a thinner film is left out
const FILE_SUFFIX: &str = ".water.json";

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct WaterFlowCell {
    /// The ground where the cell is dry.
    pub surface_height_m: f32,
    /// 0 where the cell is dry.
    pub depth_m: f32,
    pub velocity_x_mps: f32,
    pub velocity_z_mps: f32,
    /// Part of the surface that is white, 0 to 1.
    pub foam: f32,
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct WaterFlowHeader {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub cell_size_m: f32,
    pub min_x_m: f32,
    pub min_z_m: f32,
}

#[derive(Clone, Debug, Default)]
pub struct WaterFlowMap {
    pub header: WaterFlowHeader,
    pub cells: Vec<WaterFlowCell>,
}

#[derive(Clone, Debug)]
pub struct WaterFlowDescription {
    pub terrain: String,
    pub cell_size_m: f32,
    /// A stream over gravel and rocks; smooth concrete is 0.012.
    pub manning_roughness: f32,
    pub max_duration_sec: f32,
    pub sources: Vec<WaterSource>,
}

impl Default for WaterFlowDescription {
    fn default() -> Self {
        Self {
            terrain: String::new(),
            cell_size_m: 0.0,
            manning_roughness: 0.04,
            max_duration_sec: 1200.0,
            sources: Vec::new(),
        }
    }
}

pub struct BakedWaterFlow {
    pub map: WaterFlowMap,
    pub simulated_sec: f64,
}

struct RiverOnGrid {
    terrain: WaterTerrain,
    flow: SettledWaterFlow,
}

/// Cells of half the size take eight times as long, so a large grid starts from the river settled on cells of twice the
/// size. Where that one does not settle, the grid starts dry.
fn settle_river(
    description: &WaterFlowDescription,
    triangles: &[Vec3],
    cell_size_m: f32,
) -> Result<RiverOnGrid> {
    let terrain = measure_terrain(triangles, cell_size_m)?;
    let mut simulation = WaterFlowSimulation::new(
        &terrain,
        &description.sources,
        description.manning_roughness,
    )?;
    if terrain.ground_heights_m.len() >= MIN_CELLS_FOR_COARSE_START
        && let Ok(coarse) = settle_river(description, triangles, 2.0 * cell_size_m)
    {
        simulation.start_from(&coarse.terrain, &coarse.flow.cells);
    }
    let inflow = description.sources.iter().fold(0.0, |sum, source| {
        sum + f64::from(source.flow_cubic_m_per_sec)
    });
    let flow = settle_water_flow(
        &mut simulation,
        inflow,
        f64::from(description.max_duration_sec),
    )?;
    Ok(RiverOnGrid { terrain, flow })
}

fn pack(map: &WaterFlowMap, source_hash: Uuid) -> Result<Cooked> {
    let chunks = [
        Chunk::new(chunk::WATER_FLOW_HEADER, bytemuck::bytes_of(&map.header)),
        Chunk::new(chunk::WATER_FLOW_CELLS, bytemuck::cast_slice(&map.cells)),
    ];
    format::serialize_container(AssetKind::WaterFlow, source_hash, &chunks)
}

pub fn is_water_flow_file_name(name: &str) -> bool {
    name.len() > FILE_SUFFIX.len() && name.to_ascii_lowercase().ends_with(FILE_SUFFIX)
}

pub fn parse_description(text: &[u8]) -> Result<WaterFlowDescription> {
    let is_positive = |value: f32| value.is_finite() && value > 0.0;
    let root = Json::parse(text)?;
    let mut description = WaterFlowDescription::default();
    let mut reader = JsonObjectReader::new(&root, "water flow");
    reader.read_required("terrain", &mut description.terrain);
    reader.read_required("cell_size_m", &mut description.cell_size_m);
    reader.read("manning_roughness", &mut description.manning_roughness);
    reader.read("max_duration_sec", &mut description.max_duration_sec);
    reader.read_array("sources", |item| {
        let mut source = WaterSource::default();
        item.read_required("position_xz_m", &mut source.position_xz_m);
        item.read_required("radius_m", &mut source.radius_m);
        item.read_required("flow_cubic_m_per_sec", &mut source.flow_cubic_m_per_sec);
        if !item.has_error()
            && !(is_positive(source.radius_m) && is_positive(source.flow_cubic_m_per_sec))
        {
            item.fail("flow_cubic_m_per_sec", "and radius_m must be above 0");
        }
        description.sources.push(source);
    });
    if !reader.has_error() && description.sources.is_empty() {
        reader.fail("sources", "needs at least one place where water rises");
    }
    if !reader.has_error()
        && !(is_positive(description.cell_size_m) && is_positive(description.max_duration_sec))
    {
        reader.fail("cell_size_m", "and max_duration_sec must be above 0");
    }
    let roughness = description.manning_roughness;
    if !reader.has_error() && !(roughness.is_finite() && roughness >= 0.0) {
        reader.fail("manning_roughness", "must not be negative");
    }
    reader.finish()?;
    Ok(description)
}

/// `triangles` has three corners each, in the space of the terrain model.
pub fn bake_water_flow(
    description: &WaterFlowDescription,
    triangles: &[Vec3],
) -> Result<BakedWaterFlow> {
    let RiverOnGrid { terrain, flow } =
        settle_river(description, triangles, description.cell_size_m)?;
    let cells = flow
        .cells
        .iter()
        .zip(&terrain.ground_heights_m)
        .map(|(average, ground_m)| {
            let ground_m = ground_m.unwrap_or(0.0);
            if average.depth_m < MIN_WATER_DEPTH_M {
                return WaterFlowCell {
                    surface_height_m: ground_m,
                    ..WaterFlowCell::default()
                };
            }
            WaterFlowCell {
                surface_height_m: ground_m + average.depth_m,
                depth_m: average.depth_m,
                velocity_x_mps: average.discharge_xz_square_m_per_sec.x / average.depth_m,
                velocity_z_mps: average.discharge_xz_square_m_per_sec.y / average.depth_m,
                foam: 0.0,
            }
        });
    let mut map = WaterFlowMap {
        header: WaterFlowHeader {
            cell_count_x: terrain.cell_count_x,
            cell_count_z: terrain.cell_count_z,
            cell_size_m: terrain.cell_size_m,
            min_x_m: terrain.min_xz_m.x,
            min_z_m: terrain.min_xz_m.y,
        },
        cells: cells.collect(),
    };
    spread_foam(&mut map);
    Ok(BakedWaterFlow {
        map,
        simulated_sec: flow.simulated_sec,
    })
}

pub struct FreshWaterFlow {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub simulated_sec: f64,
}

pub struct WaterFlowCookSummary {
    pub key: String,
    pub surface_mesh_key: String,
    pub cooked_path: String,
    pub manifest_path: String,
    /// Nothing when the river was already cooked from this source.
    pub fresh: Option<FreshWaterFlow>,
}

pub fn cook_water_flow_file(
    input: &Path,
    output: &Path,
    key: &str,
    force: bool,
) -> Result<WaterFlowCookSummary> {
    let key = if key.is_empty() {
        format!("engine://water/{}", files::file_name_text(input))
    } else {
        key.to_owned()
    };
    let surface_mesh_key = format!("{key}/surface");
    files::check_content_root(&key)?;
    let text = files::read_file(input)?;
    let description = parse_description(&text)?;
    let terrain = load_cooked_terrain(output, &description.terrain)?;
    let title = format!("water flow {BAKE_VERSION}\n");
    let source_hash = format::content_hash(&[title.as_bytes(), &text, &terrain.identity].concat());
    if !force {
        let find =
            |key: &str, kind| files::find_cooked_path_made_from(output, key, kind, source_hash);
        let cooked_path = find(&key, AssetKind::WaterFlow);
        if let (Some(cooked_path), Some(_)) =
            (cooked_path, find(&surface_mesh_key, AssetKind::Mesh))
        {
            let manifest_path = path_text(&files::manifest_path_in(output));
            return Ok(WaterFlowCookSummary {
                key,
                surface_mesh_key,
                cooked_path,
                manifest_path,
                fresh: None,
            });
        }
    }

    let baked = bake_water_flow(&description, &terrain.triangles)?;
    let cooked = pack(&baked.map, source_hash)?;
    let surface = cook_mesh_data(&make_water_surface_mesh(&baked.map), source_hash, true)
        .context("water surface")?;
    files::write_cooked_asset(output, &surface_mesh_key, AssetKind::Mesh, &surface, force)?;
    let CookedFile {
        cooked_path,
        manifest_path,
        ..
    } = files::write_cooked_asset(output, &key, AssetKind::WaterFlow, &cooked, force)?;
    let fresh = Some(FreshWaterFlow {
        cell_count_x: baked.map.header.cell_count_x,
        cell_count_z: baked.map.header.cell_count_z,
        simulated_sec: baked.simulated_sec,
    });
    Ok(WaterFlowCookSummary {
        key,
        surface_mesh_key,
        cooked_path,
        manifest_path,
        fresh,
    })
}
