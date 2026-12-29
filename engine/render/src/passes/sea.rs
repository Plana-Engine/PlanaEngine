//! The sea: a grid of water around the camera that moves with the waves of the scene and runs up its beach.

use std::sync::Arc;

use half::f16;
use plana_asset::sea_shore::SeaShoreMap;
use plana_core::error::Result;
use plana_core::math::{Quat, Vec2, Vec3, Vec4};
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, ComputePipeline, Gpu, ShaderEntry, StorageBuffer};

use super::SharedGroups;
use crate::geometry::Geometry;
use crate::globals::FrameView;
use crate::gpu_types::{
    GpuSceneGlobals, GpuSeaPoint, GpuSeaShore, SEA_GRID_CIRCLES, SEA_GRID_SPOKES, SEA_PATCH_CELLS,
    SEA_PATCH_COUNT, SeaMeshPushConstants,
};
use crate::scene::{self, ObjectShape, RenderScene, SceneObject, SeaPatch};
use crate::textures::create_texture;

const _: () = assert!(SeaPatch::CELLS == SEA_PATCH_CELLS as usize);

const WAVE_MIPS: u32 = SEA_PATCH_CELLS.ilog2() + 1;
const GROUP_SIZE: u32 = 64;
/// After a longer time the water did not move from there to here.
const LONGEST_FRAME_SEC: f64 = 0.25;

pub struct Sea {
    move_grid: ComputePipeline,
    points: StorageBuffer<GpuSeaPoint>,
    /// The slope of the water, its foam and the mean square of the slopes. A layer for each patch.
    waves: Option<(wgpu::Texture, wgpu::TextureView)>,
    shore: Option<Shore>,
    /// Between the baked levels of the shore.
    lower_level: usize,
    last_time_sec: f64,
    /// `None` in a frame without a sea.
    grid: Option<SeaMeshPushConstants>,
}

struct Shore {
    map: Arc<SeaShoreMap>,
    ground: wgpu::TextureView,
    /// When and from where waves arrive, for each baked level of the sea.
    arrivals: Vec<wgpu::TextureView>,
}

impl Shore {
    fn new(gpu: &Gpu, map: &Arc<SeaShoreMap>) -> Self {
        let size = (map.header.cell_count_x, map.header.cell_count_z);
        let view = |label, format, cells: &[u8]| {
            let texture = create_texture(gpu, label, size, format, &[cells]);
            texture.create_view(&wgpu::TextureViewDescriptor::default())
        };
        let ground = bytemuck::cast_slice(&map.ground_heights_m);
        let levels = map.arrivals.chunks_exact(map.cells_per_level());
        Self {
            ground: view("sea ground", wgpu::TextureFormat::R32Float, ground),
            arrivals: levels
                .map(|level| {
                    let format = wgpu::TextureFormat::Rgba32Float;
                    view("sea arrivals", format, bytemuck::cast_slice(level))
                })
                .collect(),
            map: Arc::clone(map),
        }
    }
}

/// The four cells around each corner become one.
fn halved(finer: &[Vec4], side: usize) -> Vec<Vec4> {
    let half = side / 2;
    let cell = |at: usize| {
        let first = 2 * (at / half) * side + 2 * (at % half);
        (finer[first] + finer[first + 1] + finer[first + side] + finer[first + side + 1]) * 0.25
    };
    (0..half * half).map(cell).collect()
}

fn write_waves(gpu: &Gpu, texture: &wgpu::Texture, layer: u32, patch: &SeaPatch) {
    let texel = |point: &scene::SeaPoint| {
        let slope = point.slope;
        Vec4::new(slope.x, slope.y, point.foam, slope.dot(slope))
    };
    let mut texels: Vec<_> = patch.points.iter().map(texel).collect();
    for mip in 0..WAVE_MIPS {
        let side = SEA_PATCH_CELLS >> mip;
        if mip > 0 {
            texels = halved(&texels, 2 * side as usize);
        }
        let packed: Vec<_> = texels
            .iter()
            .map(|texel| texel.to_array().map(f16::from_f32))
            .collect();
        gpu.queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture,
                mip_level: mip,
                origin: wgpu::Origin3d {
                    x: 0,
                    y: 0,
                    z: layer,
                },
                aspect: wgpu::TextureAspect::All,
            },
            bytemuck::cast_slice(&packed),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(side * size_of::<[f16; 4]>() as u32),
                rows_per_image: Some(side),
            },
            wgpu::Extent3d {
                width: side,
                height: side,
                depth_or_array_layers: 1,
            },
        );
    }
}

fn create_waves(gpu: &Gpu) -> (wgpu::Texture, wgpu::TextureView) {
    let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
        label: Some("sea waves"),
        size: wgpu::Extent3d {
            width: SEA_PATCH_CELLS,
            height: SEA_PATCH_CELLS,
            depth_or_array_layers: SEA_PATCH_COUNT,
        },
        mip_level_count: WAVE_MIPS,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba16Float,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
        texture_binding_view_dimension: None,
    });
    let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
    (texture, view)
}

/// The x axis of something that lies on the water, along x and z.
fn level_axis_x(rotation: Quat) -> [f32; 2] {
    let axis = rotation * Vec3::X;
    Vec2::new(axis.x, axis.z).normalize().to_array()
}

/// Returns the lower one of the two baked levels around the water too.
fn gpu_shore(
    shore: &scene::SeaShore,
    time_sec: f64,
    water: &scene::Placement,
) -> (GpuSeaShore, usize) {
    let header = &shore.map.header;
    let to_sea = water.rotation.inverse();
    let origin = to_sea * shore.position.offset_from(water.position).as_vec3();
    let level_m = -origin.y;
    let highest = (header.level_count - 1) as f32;
    let level = ((level_m - header.lowest_level_m) / header.level_step_m).clamp(0.0, highest);
    let period_sec = f64::from(shore.wave_period_sec);
    let waves_before = (time_sec / period_sec).floor();
    let packed = GpuSeaShore {
        has_map: 1,
        level_blend: level.fract(),
        level_m,
        origin_m: [origin.x, origin.z],
        axis_x: level_axis_x(to_sea * shore.rotation),
        min_m: [header.min_x_m, header.min_z_m],
        size_m: [header.cell_count_x, header.cell_count_z]
            .map(|cells| header.cell_size_m * cells as f32),
        wave_height_m: shore.wave_height_m,
        period_sec: shore.wave_period_sec,
        wave_number: waves_before as i32,
        time_in_wave_sec: (time_sec - waves_before * period_sec) as f32,
        padding0: [0; 1],
    };
    (packed, level as usize)
}

impl Sea {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            move_grid: gpu.compute_pipeline(&ShaderEntry::new("SeaMesh", "ComputeMain"))?,
            points: StorageBuffer::new(gpu, "sea points"),
            waves: None,
            shore: None,
            lower_level: 0,
            last_time_sec: 0.0,
            grid: None,
        })
    }

    /// `vertex_base`: where the vertices of the sea go among all vertices, and among the moved ones of the frame.
    pub fn prepare(
        &mut self,
        gpu: &Gpu,
        scene: &RenderScene,
        view: &FrameView,
        vertex_base: Option<(u32, u32)>,
        globals: &mut GpuSceneGlobals,
    ) {
        self.grid = None;
        let is_sea = |object: &&SceneObject| matches!(object.shape, ObjectShape::Sea);
        let water = scene.objects.iter().find(is_sea);
        let (Some(sea), Some(water), Some((output_vertex_base, deformed_vertex_base))) =
            (&scene.sea, water, vertex_base)
        else {
            return;
        };
        let water = &water.placement;
        let points = sea.patches.iter().flat_map(|patch| &patch.points);
        let points: Vec<_> = points
            .map(|point| GpuSeaPoint {
                offset_m: point.offset_m.to_array(),
                velocity_mps: point.velocity_mps.to_array(),
                ..Default::default()
            })
            .collect();
        self.points.write(gpu, &points);
        let (texture, _) = self.waves.get_or_insert_with(|| create_waves(gpu));
        for (layer, patch) in (0..).zip(&sea.patches) {
            write_waves(gpu, texture, layer, patch);
        }

        let mut packed_shore = GpuSeaShore::default();
        if let Some(shore) = &sea.shore {
            let is_known = |known: &Shore| Arc::ptr_eq(&known.map, &shore.map);
            if !self.shore.as_ref().is_some_and(is_known) {
                self.shore = Some(Shore::new(gpu, &shore.map));
            }
            (packed_shore, self.lower_level) = gpu_shore(shore, sea.time_sec, water);
        } else {
            self.shore = None;
        }

        let camera = view.camera.world_origin;
        let origin = water.position.offset_from(camera).as_vec3();
        let patch_sizes_m = std::array::from_fn(|patch| sea.patches[patch].size_m);
        globals.has_sea_waves = 1;
        globals.sea_patch_sizes_m = patch_sizes_m;
        globals.sea_axis_x = level_axis_x(water.rotation);
        globals.sea_level_y = origin.y;
        globals.sea_origin = [origin.x, origin.z];
        globals.sea_shore = packed_shore;

        let to_sea = water.rotation.inverse();
        let camera = to_sea * camera.offset_from(water.position).as_vec3();
        let ahead = to_sea * view.camera.forward;
        let half_extents = sea.half_extents_xz_m.max(Vec2::ZERO);
        let passed_sec = sea.time_sec - std::mem::replace(&mut self.last_time_sec, sea.time_sec);
        self.grid = Some(SeaMeshPushConstants {
            output_vertex_base,
            deformed_vertex_base,
            since_last_frame_sec: if (0.0..LONGEST_FRAME_SEC).contains(&passed_sec) {
                passed_sec as f32
            } else {
                0.0
            },
            half_extents_m: half_extents.to_array(),
            grid_center_m: [
                camera.x.clamp(-half_extents.x, half_extents.x),
                camera.z.clamp(-half_extents.y, half_extents.y),
            ],
            first_circle_m: (0.08 * camera.y.abs()).max(0.15),
            view_angle_rad: ahead.z.atan2(ahead.x),
            patch_sizes_m,
            shore: packed_shore,
            padding0: [0; 1],
            padding1: [0; 3],
        });
    }

    /// What the shaders of the sea and of what stands in it read.
    pub fn bindings(&self) -> [(&'static str, BindResource<'_>); 4] {
        let shore = self.shore.as_ref();
        let arrivals = |level: usize| {
            let arrivals = &shore?.arrivals;
            arrivals.get(level.min(arrivals.len() - 1))
        };
        [
            ("SeaWaves", self.waves.as_ref().map(|(_, view)| view).into()),
            ("SeaGround", shore.map(|shore| &shore.ground).into()),
            ("SeaArrivalLower", arrivals(self.lower_level).into()),
            ("SeaArrivalHigher", arrivals(self.lower_level + 1).into()),
        ]
    }

    /// Before everything that reads the vertices of the frame.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        moved_vertices: &wgpu::Buffer,
    ) -> Result<()> {
        let Some(constants) = &self.grid else {
            return Ok(());
        };
        let own = [
            ("Point", (&self.points.buffer).into()),
            ("Vertex", (&geometry.vertices.buffer).into()),
            ("DeformedVertex", moved_vertices.into()),
        ];
        let own = self.move_grid.bind(gpu, &own)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("sea"),
            ..Default::default()
        });
        shared.set_for_computing(&mut pass, &self.move_grid);
        pass.set_bind_group(OWN_GROUP, &own, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(constants));
        let vertex_count = SEA_GRID_CIRCLES * SEA_GRID_SPOKES;
        pass.dispatch_workgroups(vertex_count.div_ceil(GROUP_SIZE), 1, 1);
        Ok(())
    }
}
