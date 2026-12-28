//! The values that every shader of a frame reads.

use std::f32::consts::FRAC_1_PI;

use plana_core::math::{Mat4, Vec2, Vec3, WorldPosition, safe_normalize};

use crate::camera::{Camera, Projection};
use crate::clouds::clouds_of;
use crate::gpu_types::{GpuSceneGlobals, SKY_TABLE_LIGHT, ScreenShape, columns};
use crate::passes::sky_light::SkyLight;
use crate::passes::taa;
use crate::scene::RenderScene;
use crate::settings::{AntiAliasingMode, WORLD_PATTERN_PERIOD_M};
use crate::shadow_cascades::ShadowCascades;

/// What the camera saw in the last frame.
#[derive(Clone, Copy, Debug)]
pub struct PreviousView {
    pub camera: WorldPosition,
    pub view_projection: Mat4,
}

/// The view that a frame draws.
#[derive(Clone, Copy)]
pub struct FrameView {
    pub camera: Camera,
    pub size: (u32, u32),
    pub to_sun: Vec3,
    /// Relative to the camera, without the jitter.
    pub view_projection: Mat4,
    /// How far temporal anti-aliasing moves the picture in this frame.
    pub jitter_ndc: Vec2,
    /// Counts the frames since the camera last jumped.
    pub temporal_frame: u32,
    pub previous: PreviousView,
    /// Whether the air and what is in it belong into the picture: neither into one of plain values nor into a plan.
    pub shows_air: bool,
}

impl FrameView {
    /// `last` is the view of the frame before, which this one goes on from.
    pub fn new(scene: &RenderScene, size: (u32, u32), last: Option<&Self>) -> Self {
        let mut camera = scene.camera;
        camera.aspect_ratio = size.0 as f32 / size.1 as f32;
        let view_projection = camera.camera_relative_view_projection();
        let post = &scene.post_process;
        let temporal_frame = last.map_or(0, |last| last.temporal_frame.wrapping_add(1));
        let is_seen_from_a_place = matches!(camera.projection, Projection::Perspective { .. });
        Self {
            camera,
            size,
            to_sun: safe_normalize(scene.direction_to_sun, Vec3::Y),
            view_projection,
            jitter_ndc: if post.anti_aliasing == AntiAliasingMode::Taa {
                taa::jitter_ndc(temporal_frame, size)
            } else {
                Vec2::ZERO
            },
            temporal_frame,
            previous: PreviousView {
                camera: last.map_or(camera, |last| last.camera).world_origin,
                view_projection: last.map_or(view_projection, |last| last.view_projection),
            },
            shows_air: is_seen_from_a_place && !post.visualization_mode.shows_values(),
        }
    }

    /// Where something that stands still in the world is now, from where the last frame showed it. Without the jitter.
    pub fn clip_from_previous_clip(&self) -> Mat4 {
        let from_camera = self.previous.camera.offset_from(self.camera.world_origin);
        self.view_projection
            * Mat4::from_translation(from_camera.as_vec3())
            * self.previous.view_projection.inverse()
    }

    pub fn inverse_size(&self) -> [f32; 2] {
        let (width, height) = self.size;
        [1.0 / width as f32, 1.0 / height as f32]
    }

    pub fn screen_shape(&self) -> ScreenShape {
        let camera = &self.camera;
        let shape = camera.view_shape();
        ScreenShape {
            inverse_resolution: self.inverse_size(),
            jitter_ndc: self.jitter_ndc.to_array(),
            half_slope: shape.half_slope.to_array(),
            half_offset: shape.half_offset.to_array(),
            near_plane: camera.near_plane_m,
            far_plane: camera.far_plane_m,
            orthographic: u32::from(camera.is_orthographic()),
        }
    }
}

pub fn scene_globals(
    scene: &RenderScene,
    view: &FrameView,
    cascades: &ShadowCascades,
    shadow_resolution: u32,
    sky_light: &SkyLight,
) -> GpuSceneGlobals {
    let mut globals = GpuSceneGlobals {
        camera_exposure: scene.camera_exposure,
        view_mode: scene.post_process.visualization_mode,
        ..Default::default()
    };
    let is_averaged = scene.post_process.anti_aliasing == AntiAliasingMode::Taa;
    fill_camera(&mut globals, view, is_averaged);
    globals.pattern_origin_and_time[3] = scene.elapsed_sec;
    fill_environment(&mut globals, scene, view, sky_light);
    fill_weather(&mut globals, scene, view.to_sun);
    for (matrix, cascade) in globals
        .cascade_view_proj
        .iter_mut()
        .zip(&cascades.view_projections)
    {
        *matrix = columns(cascade);
    }
    globals.cascade_end_distances = cascades.end_distances_m;
    globals.cascade_count = cascades.view_projections.len() as u32;
    globals.has_shadow_array = 1;
    globals.sun_shadow_texel = 1.0 / shadow_resolution as f32;
    globals
}

fn fill_camera(globals: &mut GpuSceneGlobals, view: &FrameView, is_averaged: bool) {
    let camera = &view.camera;
    let (width, height) = (view.size.0 as f32, view.size.1 as f32);
    let view_projection = columns(&view.view_projection);
    let jitter = Mat4::from_translation(view.jitter_ndc.extend(0.0));
    globals.camera_relative_view_proj = columns(&(jitter * view.view_projection));
    globals.unjittered_view_proj = view_projection;
    globals.previous_unjittered_view_proj = columns(&view.previous.view_projection);
    globals.inverse_view_proj = columns(&view.view_projection.inverse());
    globals.camera_relative_view = columns(&camera.camera_relative_view());
    let half_slope = match camera.projection {
        Projection::Perspective { fov_y_radians } => (fov_y_radians * 0.5).tan(),
        Projection::Orthographic { height_m } => {
            globals.camera_orthographic = 1;
            globals.camera_orthographic_half_height = 0.5 * height_m;
            0.0
        }
    };
    if is_averaged {
        // The average takes many samples of a pixel, so each can come from a mip a level finer.
        globals.material_mip_bias = -1.0;
    }
    globals.viewport_size_and_inverse = [width, height, 1.0 / width, 1.0 / height];
    globals.camera_params = [
        camera.near_plane_m,
        camera.far_plane_m,
        half_slope,
        camera.aspect_ratio,
    ];
    let origin = camera.world_origin;
    globals.pattern_origin_and_time = [
        within_pattern(origin.x),
        within_pattern(origin.y),
        within_pattern(origin.z),
        0.0,
    ];
}

/// Patterns over the world repeat, so a place far away need not lose digits.
pub fn within_pattern(value: f64) -> f32 {
    const PERIOD: f64 = WORLD_PATTERN_PERIOD_M as f64;
    (value - (value / PERIOD).round() * PERIOD) as f32
}

fn fill_environment(
    globals: &mut GpuSceneGlobals,
    scene: &RenderScene,
    view: &FrameView,
    sky_light: &SkyLight,
) {
    let environment = &scene.environment;
    let advanced = &scene.post_process.advanced;
    let color = |color: Vec3| color.extend(1.0).to_array();
    let sun_intensity = environment.sun_intensity_below_clouds();
    globals.direction_to_sun_and_intensity = view.to_sun.extend(sun_intensity).to_array();
    globals.sun_color_and_ibl_intensity = environment
        .sun_color
        .extend(environment.sky_intensity)
        .to_array();
    globals.sky_horizon_color = color(environment.sky_horizon_color);
    globals.sky_zenith_color = color(environment.sky_zenith_color);
    globals.ground_albedo_color = color(environment.ground_color);
    globals.has_sky_cube = 1;
    globals.has_irradiance_cube = 1;
    globals.has_prefiltered_cube = 1;
    globals.has_brdf_lut = 1;
    if let Some(radius_km) = sky_light.tables_radius_km() {
        globals.has_sky_table = 1;
        globals.clouds = clouds_of(scene, view.to_sun, sky_light.cloud_towers());
        globals.has_air_table = u32::from(view.shows_air);
        globals.camera_radius_km = radius_km;
        globals.sun_color_and_ibl_intensity[3] /= SKY_TABLE_LIGHT;
    }
    globals.shadow_normal_bias = environment.shadow_normal_bias_m;
    globals.sun_shadow_filter_scale = advanced.sun_shadow_filter_scale;
    globals.local_shadow_filter_scale = advanced.local_shadow_filter_scale;
    globals.gi_surface_bias_fraction = advanced.gi_surface_bias_fraction;
}

fn fill_weather(globals: &mut GpuSceneGlobals, scene: &RenderScene, to_sun: Vec3) {
    let (environment, weather) = (&scene.environment, &scene.weather);
    let level_sunlight = environment.sun_intensity * to_sun.y.max(0.0) * FRAC_1_PI;
    globals.cloud_sunlight_and_cover = (environment.sun_color * level_sunlight)
        .extend(environment.closed_cloud_share())
        .to_array();
    globals.cloud_transmittance = environment.cloud_transmittance;
    let luminance = environment
        .cloud_color
        .dot(Vec3::new(0.2126, 0.7152, 0.0722));
    globals.cloud_color = (environment.cloud_color * (1.0 / luminance.max(1.0e-3)))
        .extend(0.0)
        .to_array();
    let travel_km = weather.cloud_travel_m * 0.001;
    globals.cloud_travel_km = [travel_km.x, travel_km.z, 0.0, 0.0];
    globals.ground_wetness = weather.ground_wetness;
    globals.puddle_fill = weather.puddle_fill;
    globals.snow_cover = weather.snow_cover;
    globals.snow_depth_m = weather.snow_depth_m;
    globals.rain_mm_per_hour = weather.rain_mm_per_hour;
    globals.lightning_direction_and_light = weather
        .lightning_direction
        .extend(weather.lightning_illuminance * FRAC_1_PI)
        .to_array();
    globals.weather_wind_mps = weather.wind_velocity_mps.extend(0.0).to_array();
}
