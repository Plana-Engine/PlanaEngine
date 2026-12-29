//! What all toon characters share: the settings of their look, and the images their colors are looked up in.

use plana_core::NamedEnum;
use plana_core::math::{FloatExt, Vec3};
use plana_rhi::{Gpu, wgpu};

use crate::gpu_types::GpuToonLook;
use crate::instances::Instances;
use crate::settings::{ToonRampRow, ToonSettings, ToonShadingParams};
use crate::textures::create_texture;
use plana_asset::format::PartRole;

/// The passes that the toon characters of a frame need besides those of all surfaces.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ToonPasses {
    /// The hair alone, whose shadow falls on the face.
    pub hair_depth: bool,
    /// The face alone, which hides what lies behind it from what shows through the hair.
    pub face_depth: bool,
    /// The face without the eyes: the lids shade an eye, its own iris never does.
    pub lid_depth: bool,
    pub eyes_through_hair: bool,
    pub outline: bool,
}

impl ToonPasses {
    pub fn of_frame(toon: &ToonShadingParams, instances: &Instances) -> Self {
        let singles = &instances.singles;
        let has_hair = instances.hair_count > 0;
        let eyes_through_hair = toon.eyes_through_hair.enabled
            && has_hair
            && singles.iter().any(|draw| draw.opacity_through_hair > 0.0);
        Self {
            hair_depth: has_hair && (toon.bangs_shadow.enabled || eyes_through_hair),
            face_depth: eyes_through_hair && singles.iter().any(|draw| draw.is_face_part),
            lid_depth: toon.eyes.layers_blend > 0.0 && singles.iter().any(|draw| draw.covers_eyes),
            eyes_through_hair,
            outline: instances.outline_count > 0,
        }
    }
}

/// Widths in the settings are for a picture of this height.
const REFERENCE_HEIGHT_PIXELS: f32 = 1080.0;

/// Names every value, so that one that is forgotten does not compile.
pub fn toon_look(toon: &ToonShadingParams, picture_height: u32) -> GpuToonLook {
    let pixel_scale = picture_height as f32 / REFERENCE_HEIGHT_PIXELS;
    let cosine_span =
        |angle_deg: f32| (1.0 - angle_deg.clamp(5.0, 90.0).to_radians().cos()).max(1e-3);
    let (light, glow, rim, shine) = (&toon.light, &toon.skin_glow, &toon.rim, &toon.shine);
    let (bangs, hair, eyes) = (&toon.bangs_shadow, &toon.hair_shine, &toon.eyes);
    let (see_through, outline) = (&toon.eyes_through_hair, &toon.outline);
    GpuToonLook {
        direct_scale: light.direct_scale,
        ambient_scale: light.ambient_scale,
        ibl_flatten_blend: light.ibl_flatten_blend,
        min_shadow_ratio: light.min_shadow_ratio,
        max_light_ratio: light.max_ratio,
        far_side_shadow_ratio: light.far_side_shadow_ratio,
        indirect_camera_pull_blend: light.indirect_camera_pull_blend,
        indirect_head_spherical_blend: light.indirect_head_spherical_blend,
        indirect_max_saturation: light.indirect_max_saturation,
        indirect_skin_saturation: light.indirect_skin_saturation,
        indirect_min_value_ratio: light.indirect_min_value_ratio,
        indirect_max_value_ratio: light.indirect_max_value_ratio,
        local_value_preserve_blend: light.local_value_preserve_blend,
        screen_ao_strength: light.screen_ao_strength,
        shade_sky_color_blend: light.shade_sky_color_blend,
        skin_warming_ratio: light.skin_warming_ratio,
        skin_glow_tint: glow.tint.to_array(),
        skin_glow_strength: glow.strength,
        rim_enabled: u32::from(rim.enabled),
        rim_width_pixels: rim.width_pixels * pixel_scale,
        rim_depth_threshold_m: rim.depth_threshold_m,
        rim_shadow_side_scale: rim.shadow_side_scale,
        rim_light_facing_blend: rim.light_facing_blend,
        rim_fresnel_exponent: rim.fresnel_exponent,
        rim_dark_strength: rim.dark_strength,
        rim_black_surface_scale: rim.black_surface_scale,
        rim_color: rim.color.to_array(),
        rim_strength: rim.strength,
        face_sdf_softness_ratio: toon.face.sdf_softness_ratio,
        face_spherical_normal_blend: toon.face.spherical_normal_blend,
        face_nose_line_strength: toon.face.nose_line_strength,
        bangs_shadow_enabled: u32::from(bangs.enabled),
        bangs_shadow_offset_pixels: bangs.offset_pixels * pixel_scale,
        bangs_shadow_strength: bangs.strength,
        bangs_shadow_max_depth_m: bangs.max_depth_m,
        hair_shine_strength: hair.strength,
        hair_shine_exponent: hair.exponent,
        hair_shine_shift_ratio: hair.shift_ratio,
        hair_shine_spherical_blend: hair.spherical_blend,
        hair_secondary_shine_strength: hair.secondary_strength,
        hair_secondary_shine_exponent: hair.secondary_exponent,
        hair_secondary_shine_shift_ratio: hair.secondary_shift_ratio,
        hair_shine_view_lock_blend: hair.view_lock_blend,
        hair_strand_split: hair.strand_split,
        hair_fine_strand_strength: hair.fine_strand_strength,
        hair_shade_spherical_blend: hair.shade_spherical_blend,
        eye_parallax_depth_uv: eyes.parallax_depth_uv,
        eye_highlight_strength: eyes.highlight_strength,
        eye_highlight_exponent: eyes.highlight_exponent,
        eye_always_lit_ratio: eyes.always_lit_ratio,
        eye_layers_blend: eyes.layers_blend,
        see_through_max_depth_m: see_through.max_depth_m,
        see_through_horizontal_cosine_span: cosine_span(see_through.horizontal_angle_deg),
        see_through_vertical_cosine_span: cosine_span(see_through.vertical_angle_deg),
        specular_strength: shine.specular_strength,
        mat_cap_strength: shine.mat_cap_strength,
        mat_cap_shadow_scale: shine.mat_cap_shadow_scale,
        fabric_sheen_strength: shine.fabric_sheen_strength,
        fabric_rim_darkening_strength: shine.fabric_rim_darkening_strength,
        fabric_fiber_ratio: shine.fabric_fiber_ratio,
        fabric_roughness_look_blend: shine.fabric_roughness_look_blend,
        outline_width_pixels: outline.width_pixels * pixel_scale,
        outline_max_width_m: outline.max_width_m,
        outline_fade_start_m: outline.fade_start_m,
        outline_fade_end_m: outline.fade_start_m + outline.fade_length_m,
        outline_flatten_view_z_blend: outline.flatten_view_z_blend,
        outline_tint: outline.tint.to_array(),
        outline_depth_bias_ndc: outline.depth_bias_ndc,
        padding0: [0; 2],
    }
}

type RampRows = [ToonRampRow; PartRole::ALL.len()];

const RAMP_WIDTH: u32 = 256;
const MAT_CAP_SIZE: u32 = 128;

pub struct ToonImages {
    ramps: wgpu::TextureView,
    baked_ramps: RampRows,
    mat_cap: wgpu::TextureView,
}

impl ToonImages {
    pub fn new(gpu: &Gpu) -> Self {
        let baked_ramps = ToonSettings::default().ramp_rows;
        let size = (MAT_CAP_SIZE, MAT_CAP_SIZE);
        Self {
            ramps: upload_ramps(gpu, &baked_ramps),
            baked_ramps,
            mat_cap: upload(gpu, "toon metal reflection", size, &bake_mat_cap()),
        }
    }

    /// Bakes the ramps again when the settings changed.
    pub fn update(&mut self, gpu: &Gpu, rows: &RampRows) {
        if self.baked_ramps != *rows {
            self.ramps = upload_ramps(gpu, rows);
            self.baked_ramps = *rows;
        }
    }

    /// The shade colors along the turn away from the light, for each part of a character.
    pub fn ramps(&self) -> &wgpu::TextureView {
        &self.ramps
    }

    /// The painted reflection of metal, by the direction of the surface on the screen.
    pub fn mat_cap(&self) -> &wgpu::TextureView {
        &self.mat_cap
    }
}

fn upload(gpu: &Gpu, label: &str, size: (u32, u32), pixels: &[[u8; 4]]) -> wgpu::TextureView {
    let format = wgpu::TextureFormat::Rgba8Unorm;
    create_texture(gpu, label, size, format, &[pixels.as_flattened()])
        .create_view(&wgpu::TextureViewDescriptor::default())
}

fn upload_ramps(gpu: &Gpu, rows: &RampRows) -> wgpu::TextureView {
    let size = (RAMP_WIDTH, 3 * rows.len() as u32);
    upload(gpu, "toon ramps", size, &bake_ramps(rows))
}

fn rgba8(color: Vec3, alpha: f32) -> [u8; 4] {
    let color = color.extend(alpha).to_array();
    color.map(|channel| (channel.clamp(0.0, 1.0) * 255.0).round() as u8)
}

/// One row per part in each third of the picture: the base color with how far it is lit in alpha, the two shades with
/// how far the first one goes in alpha, and the highlight color.
fn bake_ramps(rows: &RampRows) -> Vec<[u8; 4]> {
    let edge = |amount: f32, softness: f32, x: f32| {
        let softness = softness.max(1e-3);
        x.smoothstep(amount - softness, amount + softness)
    };
    let lit = |row: &ToonRampRow, x| {
        let amount = edge(
            row.first_shade_amount_ratio,
            row.first_shade_softness_ratio,
            x,
        );
        rgba8(row.base_tint, amount)
    };
    let shade = |row: &ToonRampRow, x| {
        let first = edge(
            row.second_shade_amount_ratio,
            row.second_shade_softness_ratio,
            x,
        );
        rgba8(
            row.second_shade_tint.lerp(row.first_shade_tint, first),
            first,
        )
    };
    let highlight = |row: &ToonRampRow, _| rgba8(row.highlight_tint, 1.0);
    let thirds: [&dyn Fn(&ToonRampRow, f32) -> [u8; 4]; 3] = [&lit, &shade, &highlight];
    let mut pixels = Vec::with_capacity(3 * rows.len() * RAMP_WIDTH as usize);
    for third in thirds {
        for row in rows {
            let places = (0..RAMP_WIDTH).map(|x| (x as f32 + 0.5) / RAMP_WIDTH as f32);
            pixels.extend(places.map(|x| third(row, x)));
        }
    }
    pixels
}

fn bake_mat_cap() -> Vec<[u8; 4]> {
    let key_light = Vec3::new(-0.45, 0.55, 0.7).normalize();
    let across = |pixel: u32| (pixel as f32 + 0.5) / MAT_CAP_SIZE as f32 * 2.0 - 1.0;
    let mut pixels = Vec::with_capacity((MAT_CAP_SIZE * MAT_CAP_SIZE) as usize);
    for y in 0..MAT_CAP_SIZE {
        for x in 0..MAT_CAP_SIZE {
            let (x, y) = (across(x), -across(y));
            let normal = Vec3::new(x, y, (1.0 - (x * x + y * y).min(1.0)).sqrt());
            let reflected = Vec3::NEG_Z - normal * (2.0 * normal.dot(Vec3::NEG_Z));
            let sky = y.smoothstep(-0.3, -0.08);
            let horizon = y.smoothstep(0.08, 0.16) * (1.0 - y.smoothstep(0.42, 0.56));
            let highlight = reflected.dot(key_light).smoothstep(0.8, 0.88);
            let fresnel = (1.0 - normal.z).powi(3);
            let value = 0.12_f32.lerp(0.4, sky) + 0.55 * horizon + highlight + 0.22 * fresnel;
            pixels.push(rgba8(Vec3::splat(value.min(1.0)), 1.0));
        }
    }
    pixels
}
