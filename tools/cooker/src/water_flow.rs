//! Bakes where a river runs over a cooked terrain model: height, depth, velocity and foam per cell, and the mesh of the
//! water surface under <key>/surface. Only the highest ground at each spot counts, so a bridge or an overhang in the
//! terrain model blocks the water.

use std::path::Path;

use crate::files::{self, CookedFile};
use crate::format::{self, AssetKind, Chunk, Cooked, WaterFlowCell, WaterFlowHeader, chunk};
use crate::mesh::cook_mesh_data;
use crate::terrain_grid::{WaterTerrain, load_cooked_terrain, measure_terrain};
use crate::water_simulation::{
    SettledWaterFlow, WaterFlowSimulation, WaterSource, settle_water_flow,
};
use crate::water_surface::{make_water_surface_mesh, spread_foam};
use plana_asset::manifest::check_asset_key;
use plana_asset::source_files::WATER_FLOW_SUFFIX;
use plana_asset::water_flow::WaterFlowMap;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::reader::read_object;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

/// Raise it when the same file and terrain give another flow, so that they cook again.
const BAKE_VERSION: u32 = 2;
const MIN_CELLS_FOR_COARSE_START: usize = 10_000;
const MIN_WATER_DEPTH_M: f32 = 0.005; // a thinner film is left out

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

pub fn pack(map: &WaterFlowMap, source_hash: Uuid) -> Result<Cooked> {
    let chunks = [
        Chunk::new(chunk::WATER_FLOW_HEADER, bytemuck::bytes_of(&map.header)),
        Chunk::new(chunk::WATER_FLOW_CELLS, bytemuck::cast_slice(&map.cells)),
    ];
    format::serialize_container(AssetKind::WaterFlow, source_hash, &chunks)
}

pub fn is_water_flow_file_name(name: &str) -> bool {
    name.len() > WATER_FLOW_SUFFIX.len() && name.to_ascii_lowercase().ends_with(WATER_FLOW_SUFFIX)
}

pub fn parse_description(text: &[u8]) -> Result<WaterFlowDescription> {
    let is_positive = |value: f32| value.is_finite() && value > 0.0;
    let root = Json::parse(text)?;
    read_object(&root, "water flow", |flow| {
        let usual = WaterFlowDescription::default();
        let description = WaterFlowDescription {
            terrain: flow.required("Terrain")?,
            cell_size_m: flow.required("CellSizeM")?,
            manning_roughness: flow.get_or("ManningRoughness", usual.manning_roughness)?,
            max_duration_sec: flow.get_or("MaxDurationSec", usual.max_duration_sec)?,
            sources: flow.array("Sources", |item| {
                let source = WaterSource {
                    position_xz_m: item.required("PositionXzM")?,
                    radius_m: item.required("RadiusM")?,
                    flow_cubic_m_per_sec: item.required("FlowCubicMPerSec")?,
                };
                if !(is_positive(source.radius_m) && is_positive(source.flow_cubic_m_per_sec)) {
                    return Err(item.error("FlowCubicMPerSec", "and RadiusM must be above 0"));
                }
                Ok(source)
            })?,
        };
        if description.sources.is_empty() {
            return Err(flow.error("Sources", "needs at least one place where water rises"));
        }
        if !(is_positive(description.cell_size_m) && is_positive(description.max_duration_sec)) {
            return Err(flow.error("CellSizeM", "and MaxDurationSec must be above 0"));
        }
        let roughness = description.manning_roughness;
        if !(roughness.is_finite() && roughness >= 0.0) {
            return Err(flow.error("ManningRoughness", "must not be negative"));
        }
        Ok(description)
    })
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
    check_asset_key(&key)?;
    let text = read_file(input)?;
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
    let surface = cook_mesh_data(&make_water_surface_mesh(&baked.map), source_hash)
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
