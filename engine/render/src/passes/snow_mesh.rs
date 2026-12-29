//! The snow on the terrain around the camera: grids of vertices that a compute shader lifts to the top of the snow and
//! presses down in the marks.

use std::sync::Arc;

use plana_asset::terrain::Terrain;
use plana_core::error::Result;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_rhi::wgpu;
use plana_rhi::{ComputePipeline, Gpu, OWN_GROUP, ShaderEntry};

use super::SharedGroups;
use crate::geometry::Geometry;
use crate::gpu_types::{
    SNOW_GRID_CELL_M, SNOW_GRID_CELLS, SNOW_GRID_LEVELS, SnowMeshPushConstants, columns,
};
use crate::scene::RenderScene;
use crate::soft_ground::SnowGround;
use crate::textures::create_texture;

pub const VERTEX_COUNT: u32 = SNOW_GRID_LEVELS * VERTICES_PER_SIDE * VERTICES_PER_SIDE;
const VERTICES_PER_SIDE: u32 = SNOW_GRID_CELLS + 1;
const GROUP_SIZE: u32 = 64;

/// From the finest grid to the coarsest. Each leaves out the middle, where the finer ones are.
pub fn grid_indices() -> Vec<u32> {
    let levels = (0..SNOW_GRID_LEVELS).flat_map(|level| {
        let cells = (0..SNOW_GRID_CELLS).flat_map(|z| (0..SNOW_GRID_CELLS).map(move |x| (x, z)));
        cells.map(move |(x, z)| (level, x, z))
    });
    const HOLE: std::ops::Range<u32> = SNOW_GRID_CELLS / 4..SNOW_GRID_CELLS - SNOW_GRID_CELLS / 4;
    let is_drawn =
        |&(level, x, z): &(u32, u32, u32)| level == 0 || !(HOLE.contains(&x) && HOLE.contains(&z));
    levels
        .filter(is_drawn)
        .flat_map(|(level, x, z)| {
            let first = (level * VERTICES_PER_SIDE + z) * VERTICES_PER_SIDE + x;
            let south = first + VERTICES_PER_SIDE;
            [first, south, first + 1, first + 1, south, south + 1]
        })
        .collect()
}

/// Where the middle of the grids is on the terrain. It moves in steps, so that vertices do not swim over the ground.
pub fn grid_center(ground: &SnowGround, camera: WorldPosition) -> Vec3 {
    const STEP_M: f32 = 2.0 * SNOW_GRID_CELL_M * (1 << (SNOW_GRID_LEVELS - 1)) as f32;
    let to_terrain = ground.placement.camera_relative(camera).inverse();
    let from = to_terrain.transform_point3(Vec3::ZERO);
    let snap = |value: f32| (value / STEP_M).round() * STEP_M;
    Vec3::new(snap(from.x), from.y, snap(from.z))
}

/// Around the middle of the grids.
pub fn grid_radius_m() -> f32 {
    let half_side = 0.5 * SNOW_GRID_CELLS as f32 * SNOW_GRID_CELL_M;
    half_side * (1 << (SNOW_GRID_LEVELS - 1)) as f32 * std::f32::consts::SQRT_2
}

pub struct SnowMesh {
    lay_snow: ComputePipeline,
    heights: Option<(Arc<Terrain>, Vec4, wgpu::TextureView)>,
}

fn upload_heights(gpu: &Gpu, ground: &SnowGround) -> wgpu::TextureView {
    let terrain = &ground.terrain;
    let size = (terrain.header.sample_count_x, terrain.header.sample_count_z);
    let samples = (0..size.1).flat_map(|z| (0..size.0).map(move |x| (x, z)));
    let texels: Vec<_> = samples
        .zip(&terrain.layer_weights_rgba8)
        .map(|((x, z), weights)| {
            let weights = weights
                .to_le_bytes()
                .map(|weight| f32::from(weight) / 255.0);
            let mud = Vec4::from(weights).dot(ground.mud_layers);
            [terrain.height_m(x, z), 1.0 - mud]
        })
        .collect();
    let texels: &[u8] = bytemuck::cast_slice(&texels);
    let format = wgpu::TextureFormat::Rg32Float;
    let texture = create_texture(gpu, "ground below the snow", size, format, &[texels]);
    texture.create_view(&wgpu::TextureViewDescriptor::default())
}

impl SnowMesh {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            lay_snow: gpu.compute_pipeline(&ShaderEntry::new("SnowMesh", "ComputeMain"))?,
            heights: None,
        })
    }

    /// Before everything that reads the vertices of the frame. `vertex_base`: where the vertices of the snow go among all
    /// vertices, and among the moved ones of the frame.
    #[expect(clippy::too_many_arguments)]
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        scene: &RenderScene,
        camera: WorldPosition,
        vertex_base: Option<(u32, u32)>,
        geometry: &Geometry,
        moved_vertices: &wgpu::Buffer,
        globals: &wgpu::Buffer,
    ) -> Result<()> {
        let (Some(ground), Some((output_vertex_base, deformed_vertex_base))) =
            (&scene.snow_ground, vertex_base)
        else {
            self.heights = None;
            return Ok(());
        };
        let terrain = &ground.terrain;
        let is_known = |(known, mud_layers, _): &(Arc<Terrain>, Vec4, _)| {
            Arc::ptr_eq(known, terrain) && *mud_layers == ground.mud_layers
        };
        if !self.heights.as_ref().is_some_and(is_known) {
            self.heights = Some((
                Arc::clone(terrain),
                ground.mud_layers,
                upload_heights(gpu, ground),
            ));
        }
        let center = grid_center(ground, camera);
        let constants = SnowMeshPushConstants {
            terrain_to_camera: columns(&ground.placement.camera_relative(camera)),
            output_vertex_base,
            deformed_vertex_base,
            grid_center_m: [center.x, center.z],
            sample_counts: [terrain.header.sample_count_x, terrain.header.sample_count_z],
            terrain_cell_m: terrain.header.cell_size_m,
            padding0: [0; 1],
        };
        let heights = self.heights.as_ref().map(|(_, _, view)| view);
        let own = [
            ("Globals", globals.into()),
            ("TerrainHeights", heights.into()),
            ("Vertex", (&geometry.vertices.buffer).into()),
            ("DeformedVertex", moved_vertices.into()),
        ];
        let own = self.lay_snow.bind(gpu, &own)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("snow mesh"),
            ..Default::default()
        });
        shared.set_for_computing(&mut pass, &self.lay_snow);
        pass.set_bind_group(OWN_GROUP, &own, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.dispatch_workgroups(VERTEX_COUNT.div_ceil(GROUP_SIZE), 1, 1);
        Ok(())
    }
}
