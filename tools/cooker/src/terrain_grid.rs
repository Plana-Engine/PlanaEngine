//! The ground of a cooked terrain model as a grid of heights.

use std::path::Path;

use crate::files::{self, path_text};
use crate::format;
use crate::format::{
    Directory, LodSlice, MeshHeader, StaticVertex, SubmeshRecord, chunk, read_pod, read_pods,
};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::{Mat4, Vec2, Vec3, Vec4, max, min};
use plana_core::uuid::Uuid;

const MAX_CELLS: u64 = 16_000_000;

pub struct CookedTerrain {
    pub triangles: Vec<Vec3>,
    /// Changes with the terrain.
    pub identity: Vec<u8>,
}

#[derive(Clone, Debug, Default)]
pub struct WaterTerrain {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub cell_size_m: f32,
    pub min_xz_m: Vec2,
    /// Along +X, then +Z; nothing where there is no ground.
    pub ground_heights_m: Vec<Option<f32>>,
}

struct TerrainMesh {
    content_hash: Uuid,
    vertices: Vec<StaticVertex>,
    indices: Vec<u32>,
    submeshes: Vec<SubmeshRecord>,
}

fn is_inside(slice: &LodSlice, submesh: &SubmeshRecord, indices: &[u32]) -> bool {
    let begin = slice.first_index as usize;
    let range = indices.get(begin..begin + slice.index_count as usize);
    slice.index_count.is_multiple_of(3)
        && range.is_some_and(|range| range.iter().all(|&index| index < submesh.vertex_count))
}

fn read_mesh(file: &Path) -> Result<TerrainMesh> {
    let bytes = files::read_file(file)?;
    let directory = Directory::parse(&bytes)?;
    if directory.header.kind != format::AssetKind::Mesh as u8 {
        bail!("not a mesh container");
    }
    let chunk = |id| directory.chunk(&bytes, id).unwrap_or_default();
    let Some(header) = read_pod::<MeshHeader>(chunk(chunk::MESH_HEADER), 0) else {
        bail!("the mesh has no header");
    };
    let submeshes: Option<Vec<SubmeshRecord>> = read_pods(chunk(chunk::SUBMESH_TABLE));
    let vertices: Option<Vec<StaticVertex>> = read_pods(chunk(chunk::VERTEX_BASE));
    let indices: Option<Vec<u32>> = read_pods(chunk(chunk::INDEX_U32));
    let (Some(submeshes), Some(vertices), Some(indices)) = (submeshes, vertices, indices) else {
        bail!("a table of the mesh is cut short");
    };
    let sizes = [
        header.submesh_count as usize,
        header.total_vertex_count as usize,
        header.total_index_count as usize,
    ];
    if sizes != [submeshes.len(), vertices.len(), indices.len()] {
        bail!("the tables of the mesh do not match its header");
    }
    for submesh in &submeshes {
        let last_vertex = u64::from(submesh.base_vertex) + u64::from(submesh.vertex_count);
        let lods = submesh
            .lods
            .get(..submesh.lod_count as usize)
            .filter(|lods| !lods.is_empty());
        if last_vertex > vertices.len() as u64
            || !lods
                .is_some_and(|lods| lods.iter().all(|slice| is_inside(slice, submesh, &indices)))
        {
            bail!("a submesh has a bad LOD count, vertex range or index range");
        }
    }
    let [high, low] = directory.header.content_hash;
    Ok(TerrainMesh {
        content_hash: Uuid { high, low },
        vertices,
        indices,
        submeshes,
    })
}

fn node_matrix(values: Option<&[plana_core::json::Json]>) -> Result<Mat4> {
    let Some(values) = values else {
        return Ok(Mat4::default());
    };
    let numbers: Option<Vec<f32>> = values.iter().map(plana_core::json::Json::as_f32).collect();
    let Some(numbers) = numbers.and_then(|numbers| <[f32; 16]>::try_from(numbers).ok()) else {
        bail!("a node's matrix must hold 16 numbers (column-major 4x4)");
    };
    Ok(Mat4::from_columns(&numbers))
}

pub fn load_cooked_terrain(cooked: &Path, model_key: &str) -> Result<CookedTerrain> {
    let folder = path_text(cooked);
    let manifest_file = files::manifest_path_in(cooked);
    let manifest = if manifest_file.exists() {
        files::load_manifest(&manifest_file)
    } else {
        Ok(plana_core::json::Json::object())
    };
    let manifest = manifest.map_err(|_| {
        Error::new(
            ErrorCode::IoFailed,
            format!("cannot read the cooked assets in '{folder}'"),
        )
    })?;
    let model = manifest.get("models").get(model_key);
    if model.is_null() {
        let message =
            format!("the terrain model '{model_key}' is not in '{folder}'; cook it first");
        return Err(Error::new(ErrorCode::NotFound, message));
    }
    let mut terrain = CookedTerrain {
        triangles: Vec::new(),
        identity: Vec::new(),
    };
    for node in model.get("nodes").elements() {
        let mesh_key = node.str_or("mesh", "");
        let cooked_path = Path::new(files::cooked_path_of(manifest.get("assets").get(mesh_key)));
        let file = cooked.join(cooked_path.file_name().unwrap_or_default());
        let mesh = read_mesh(&file).map_err(|error| {
            log::warn!("mesh '{mesh_key}': {error}");
            Error::invalid(format!("the terrain mesh '{mesh_key}' could not be loaded"))
        })?;
        let matrix = node.find("matrix").map(plana_core::json::Json::elements);
        let local_to_model = node_matrix(matrix)?;
        terrain
            .identity
            .extend_from_slice(mesh.content_hash.to_string().as_bytes());
        terrain
            .identity
            .extend_from_slice(bytemuck::bytes_of(&local_to_model.to_columns()));
        for submesh in &mesh.submeshes {
            let finest = submesh.lods[0];
            for offset in 0..finest.index_count {
                let vertex =
                    submesh.base_vertex + mesh.indices[(finest.first_index + offset) as usize];
                let [x, y, z] = mesh.vertices[vertex as usize].position;
                terrain
                    .triangles
                    .push((local_to_model * Vec4::new(x, y, z, 1.0)).xyz());
            }
        }
    }
    Ok(terrain)
}

fn raise_ground(terrain: &mut WaterTerrain, face: &[Vec3]) {
    let to_cells = |corner: Vec3| {
        let cells = (Vec2::new(corner.x, corner.z) - terrain.min_xz_m) / terrain.cell_size_m;
        cells - Vec2::splat(0.5)
    };
    let (a, b, c) = (to_cells(face[0]), to_cells(face[1]), to_cells(face[2]));
    let area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if area == 0.0 {
        return; // a wall seen from above
    }
    let low = a.min(b.min(c));
    let high = a.max(b.max(c));
    let low = [max(low.x.ceil() as i32, 0), max(low.y.ceil() as i32, 0)];
    let high = [
        min(high.x.floor() as i32, terrain.cell_count_x as i32 - 1),
        min(high.y.floor() as i32, terrain.cell_count_z as i32 - 1),
    ];
    for row in low[1]..=high[1] {
        for column in low[0]..=high[0] {
            let (x, z) = (column as f32, row as f32);
            let weight_b = ((x - a.x) * (c.y - a.y) - (c.x - a.x) * (z - a.y)) / area;
            let weight_c = ((b.x - a.x) * (z - a.y) - (x - a.x) * (b.y - a.y)) / area;
            // A cell center on the edge between two faces belongs to both, not to neither.
            const SLACK: f32 = 1e-4;
            if weight_b < -SLACK || weight_c < -SLACK || weight_b + weight_c > 1.0 + SLACK {
                continue;
            }
            let height =
                face[0].y + weight_b * (face[1].y - face[0].y) + weight_c * (face[2].y - face[0].y);
            let index = row as usize * terrain.cell_count_x as usize + column as usize;
            let ground = &mut terrain.ground_heights_m[index];
            *ground = Some(max(ground.unwrap_or(height), height));
        }
    }
}

/// The highest ground in each cell. `triangles` has three corners each.
pub fn measure_terrain(triangles: &[Vec3], cell_size_m: f32) -> Result<WaterTerrain> {
    let mut low = Vec3::splat(f32::MAX);
    let mut high = Vec3::splat(f32::MIN);
    for &corner in triangles {
        if !corner.is_finite() {
            bail!("the terrain has a corner that is not finite");
        }
        low = low.min(corner);
        high = high.max(corner);
    }
    let count = |low: f32, high: f32| {
        if triangles.is_empty() {
            0.0
        } else {
            (f64::from((high - low) / cell_size_m) + 1e-3).floor()
        }
    };
    let (count_x, count_z) = (count(low.x, high.x), count(low.z, high.z));
    if count_x < 1.0 || count_z < 1.0 || count_x * count_z > MAX_CELLS as f64 {
        bail!(
            "the terrain is {count_x:.0} x {count_z:.0} cells of {cell_size_m} m; it has to be 1 to {MAX_CELLS} cells \
             in all, so change cell_size_m"
        );
    }
    let mut terrain = WaterTerrain {
        cell_count_x: count_x as u32,
        cell_count_z: count_z as u32,
        cell_size_m,
        min_xz_m: Vec2::new(low.x, low.z),
        ground_heights_m: Vec::new(),
    };
    terrain.ground_heights_m.resize(
        terrain.cell_count_x as usize * terrain.cell_count_z as usize,
        None,
    );
    for face in triangles.as_chunks::<3>().0 {
        raise_ground(&mut terrain, face);
    }
    Ok(terrain)
}
