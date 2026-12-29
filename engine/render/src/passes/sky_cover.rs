//! The depth of the scene seen along the falling rain. It tells what lies under a roof.

use plana_core::math::{Mat4, Vec2, Vec3, WorldPosition, look_to_mat4, orthographic};
use plana_rhi::wgpu;
use plana_rhi::{Gpu, TargetTexture};

use super::SharedGroups;
use super::culling::{CullView, Culling};
use super::shadows::{CasterPipelines, EMPTY};
use crate::draw_lists::{CasterKind, DrawList};
use crate::frustum::Frustum;
use crate::geometry::Geometry;
use crate::gpu_types::{GpuSceneGlobals, ShadowPushConstants, columns};
use crate::settings::WeatherSettings;

const TEXELS: u32 = 2048;
const HALF_WIDTH_M: f32 = 64.0;
const ABOVE_M: f32 = 150.0;
const BELOW_M: f32 = 100.0;
/// The map goes along with the camera in steps, so that it need not be drawn in each frame.
const STEP_M: f64 = 8.0;
/// Doors and other things that move change the cover without a word, so the map is drawn again this often.
const MAX_AGE_FRAMES: u32 = 8;

#[derive(Default)]
pub struct SkyCover {
    /// Made when something first falls from the sky.
    map: Option<TargetTexture>,
    /// `None` when nothing falls from the sky.
    placed: Option<PlacedMap>,
}

#[derive(Clone, Copy)]
struct PlacedMap {
    center: WorldPosition,
    fall: Vec3,
    /// Relative to the camera of this frame.
    view_projection: Mat4,
    age_frames: u32,
}

impl PlacedMap {
    fn seen_from(center: WorldPosition, fall: Vec3, camera: WorldPosition) -> Mat4 {
        let projection = orthographic(
            -HALF_WIDTH_M,
            HALF_WIDTH_M,
            -HALF_WIDTH_M,
            HALF_WIDTH_M,
            -ABOVE_M,
            BELOW_M,
        );
        let from_camera = center.offset_from(camera).as_vec3();
        projection * look_to_mat4(from_camera, fall, Vec3::NEG_Z)
    }
}

/// Of the rain or the snow, whichever there is more of.
fn fall_direction(weather: &WeatherSettings) -> Vec3 {
    const STEEPEST: f32 = 0.6;
    let velocity = if weather.snow_mm_per_hour > weather.rain_mm_per_hour {
        weather.snow_velocity_mps
    } else {
        weather.rain_velocity_mps
    };
    let slope = Vec2::new(velocity.x, velocity.z) * (1.0 / (-velocity.y).max(0.1));
    let slope = slope * (STEEPEST / slope.length().max(STEEPEST));
    Vec3::new(slope.x, -1.0, slope.y).normalize()
}

fn center_near(camera: WorldPosition) -> WorldPosition {
    let snap = |value: f64| (value / STEP_M + 0.5).floor() * STEP_M;
    WorldPosition::new(snap(camera.x), snap(camera.y), snap(camera.z))
}

impl SkyCover {
    pub fn map(&self) -> Option<&wgpu::TextureView> {
        self.map.as_ref().map(|map| &map.read_view)
    }

    pub fn place(&mut self, gpu: &Gpu, weather: &WeatherSettings, camera: WorldPosition) {
        const SAME_DIRECTION_COSINE: f32 = 0.9999;
        if !weather.stops_at_roofs() {
            self.placed = None;
            return;
        }
        self.map.get_or_insert_with(|| {
            let size = (TEXELS, TEXELS);
            gpu.target("sky cover", size, wgpu::TextureFormat::Depth32Float)
        });
        let (center, fall) = (center_near(camera), fall_direction(weather));
        let is_usable = |map: &PlacedMap| {
            map.center == center
                && map.fall.dot(fall) >= SAME_DIRECTION_COSINE
                && map.age_frames + 1 < MAX_AGE_FRAMES
        };
        let mut map = match self.placed {
            Some(map) if is_usable(&map) => PlacedMap {
                age_frames: map.age_frames + 1,
                ..map
            },
            _ => PlacedMap {
                center,
                fall,
                view_projection: Mat4::IDENTITY,
                age_frames: 0,
            },
        };
        map.view_projection = PlacedMap::seen_from(map.center, map.fall, camera);
        self.placed = Some(map);
    }

    pub fn fill(&self, globals: &mut GpuSceneGlobals) {
        if let Some(map) = &self.placed {
            globals.has_sky_cover = 1;
            globals.sky_cover_view_proj = columns(&map.view_projection);
            globals.sky_cover_width_m = 2.0 * HALF_WIDTH_M;
            globals.sky_cover_depth_m = ABOVE_M + BELOW_M;
        }
    }

    /// Where the map has to be drawn from in this frame.
    fn drawn_from(&self) -> Option<&Mat4> {
        self.placed
            .as_ref()
            .filter(|map| map.age_frames == 0)
            .map(|map| &map.view_projection)
    }

    pub fn cull_views(&self) -> impl Iterator<Item = CullView> {
        self.drawn_from().into_iter().flat_map(|view_projection| {
            // What stands higher than the map reaches still keeps the rain off.
            let frustum = Frustum::new(view_projection).without_near_side();
            CasterKind::ALL.map(|casters| CullView {
                list: DrawList::SkyCover(casters),
                leaves_out_light_sources: false,
                frustum,
            })
        })
    }

    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        casters: &CasterPipelines,
    ) {
        if let (Some(map), Some(view_projection)) = (&self.map, self.drawn_from()) {
            let constants = ShadowPushConstants {
                light_view_proj: columns(view_projection),
                holds_plants_still: 0,
                padding0: [0; 3],
            };
            casters.record(
                encoder,
                &map.view,
                None,
                EMPTY,
                |pass, pipeline, casters| {
                    geometry.set_on(pass);
                    shared.set_for_drawing(pass, pipeline);
                    pass.set_immediates(0, bytemuck::bytes_of(&constants));
                    culling.draw(pass, DrawList::SkyCover(casters));
                },
            );
        }
    }
}
