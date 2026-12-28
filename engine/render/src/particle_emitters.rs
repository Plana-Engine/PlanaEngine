//! Emitters as the particle shaders read them.

use plana_core::math::{Vec2, Vec3, WorldPosition, safe_normalize};

use crate::gpu_types::{
    GpuParticleEmitter, INVALID_BINDLESS_INDEX, PARTICLE_FLAG_ADDITIVE, PARTICLE_FLAG_ALIGNED_MASK,
    PARTICLE_FLAG_FACES_EFFECT, PARTICLE_FLAG_LIT, PARTICLE_FLAG_MATERIAL, PARTICLE_FLAG_MESH,
    PARTICLE_FLAG_REFRACTION, PARTICLE_FLAG_RIBBON, PARTICLE_FLAG_SHADES_EFFECT,
    PARTICLE_FLAG_SIX_WAY_LIGHT, PARTICLE_FLAG_SPAWNS_ALONG_PATH, PARTICLE_FLAG_STANDING,
};
use crate::scene::{PARTICLE_CURVE_MAX_KEYS, ParticleCurveKey, ParticleEmitter, ParticleShape};

/// Places in the texture table; none for what an emitter does not have or what is not loaded.
#[derive(Clone, Copy, Debug, Default)]
pub struct EmitterTextures {
    pub color: Option<u32>,
    pub six_way_negative: Option<u32>,
    pub flipbook_motion: Option<u32>,
    pub alpha_mask: Option<u32>,
    pub emission: Option<u32>,
    pub distortion: Option<u32>,
    pub dissolve: Option<u32>,
}

/// Two keys fit into one vector.
fn pack_curve(keys: &[ParticleCurveKey<f32>]) -> ([[f32; 4]; PARTICLE_CURVE_MAX_KEYS / 2], u32) {
    let mut packed = [[0.0; 4]; PARTICLE_CURVE_MAX_KEYS / 2];
    let keys = &keys[..keys.len().min(PARTICLE_CURVE_MAX_KEYS)];
    for (pair, two_keys) in packed.iter_mut().zip(keys.chunks(2)) {
        for (key, place) in two_keys.iter().zip(pair.chunks_mut(2)) {
            place.copy_from_slice(&[key.life_fraction, key.value]);
        }
    }
    (packed, keys.len() as u32)
}

fn flags_of(emitter: &ParticleEmitter, textures: &EmitterTextures) -> u32 {
    let is_ribbon = emitter.shape == ParticleShape::Ribbon;
    let has_material = textures.dissolve.is_some()
        || textures.distortion.is_some()
        || textures.alpha_mask.is_some()
        || textures.emission.is_some()
        || emitter.uv_scroll_per_sec != Vec2::ZERO;
    let is_aligned = emitter
        .dissolve
        .as_ref()
        .is_some_and(|dissolve| dissolve.aligned);
    [
        (emitter.lit, PARTICLE_FLAG_LIT),
        (emitter.additive, PARTICLE_FLAG_ADDITIVE),
        (is_ribbon, PARTICLE_FLAG_RIBBON),
        (
            matches!(emitter.shape, ParticleShape::Mesh(_)),
            PARTICLE_FLAG_MESH,
        ),
        (has_material, PARTICLE_FLAG_MATERIAL),
        (emitter.refraction_strength > 0.0, PARTICLE_FLAG_REFRACTION),
        (emitter.standing_height_ratio > 0.0, PARTICLE_FLAG_STANDING),
        (
            textures.six_way_negative.is_some() && textures.color.is_some(),
            PARTICLE_FLAG_SIX_WAY_LIGHT,
        ),
        (emitter.faces_effect, PARTICLE_FLAG_FACES_EFFECT),
        (
            is_ribbon || emitter.spawns_continuously,
            PARTICLE_FLAG_SPAWNS_ALONG_PATH,
        ),
        (is_aligned, PARTICLE_FLAG_ALIGNED_MASK),
        (emitter.shades_effect, PARTICLE_FLAG_SHADES_EFFECT),
    ]
    .iter()
    .filter(|(is_set, _)| *is_set)
    .fold(0, |flags, (_, flag)| flags | flag)
}

/// Its particles are at places relative to the anchor. What the frame gives the emitter is still missing: its slots, its
/// instances, its run and its neighbors.
#[expect(clippy::too_many_lines)]
pub fn gpu_emitter(
    emitter: &ParticleEmitter,
    textures: &EmitterTextures,
    anchor: WorldPosition,
    camera: WorldPosition,
) -> GpuParticleEmitter {
    let place = |texture: Option<u32>| texture.unwrap_or(INVALID_BINDLESS_INDEX);
    let pair = |least_and_most: Vec2| [least_and_most.x, least_and_most.y];
    let ([speed_min, speed_max], [life_min, life_max]) =
        (pair(emitter.speed_mps), pair(emitter.lifetime_sec));
    let [size_min, size_max] = pair(emitter.size_m);
    let ([angle_min, angle_max], [turn_min, turn_max]) = (
        pair(emitter.rotation_radians),
        pair(emitter.rotation_speed_radians_per_sec),
    );
    let (uv_scroll, distortion_scroll) =
        (emitter.uv_scroll_per_sec, emitter.distortion_scroll_per_sec);
    let flipbook = &emitter.flipbook;
    let (size_keys, size_key_count) = pack_curve(&emitter.size_over_life);
    let mut gpu = GpuParticleEmitter {
        anchor_and_drag: (anchor.offset_from(camera).as_vec3())
            .extend(emitter.drag_per_sec.max(0.0))
            .to_array(),
        source_and_pull: (emitter.origin.offset_from(anchor).as_vec3())
            .extend(emitter.vortex_pull_mps2)
            .to_array(),
        source_axis_and_swirl: safe_normalize(emitter.axis, Vec3::NEG_Z)
            .extend(emitter.vortex_swirl_mps2)
            .to_array(),
        spawn_ring_and_end_radius: [
            emitter.spawn_ring_radius_m,
            emitter.spawn_ring_width_m,
            emitter.vortex_end_radius_m.max(0.0),
            0.0,
        ],
        spawn_radius_m: emitter.spawn_sphere_radius_m.max(0.0),
        cone_half_angle_radians: emitter.cone_half_angle_radians,
        cone_inner_half_angle_radians: emitter.cone_inner_half_angle_radians,
        speed_and_lifetime: [speed_min, speed_max, life_min, life_max],
        size_and_emissive: [
            size_min,
            size_max,
            emitter.emissive_scale.max(0.0),
            emitter.velocity_stretch_sec.max(0.0),
        ],
        color_min: emitter.color_min.to_array(),
        color_max: emitter.color_max.to_array(),
        acceleration_and_turbulence: emitter
            .acceleration_mps2
            .extend(emitter.turbulence_strength_mps2.max(0.0))
            .to_array(),
        turbulence_scale_m: emitter.turbulence_scale_m.max(0.01),
        standing_height_ratio: emitter.standing_height_ratio.max(0.0),
        flags: flags_of(emitter, textures),
        self_shadow: emitter.self_shadow.max(0.0),
        size_keys,
        size_key_count,
        rotation: [angle_min, angle_max, turn_min, turn_max],
        flipbook: [
            flipbook.frames_per_sec.max(0.0),
            f32::from(flipbook.random_start_frame),
            flipbook.skip_frames as f32,
            0.0,
        ],
        flipbook_columns: flipbook.columns.clamp(1, 0xFFFF),
        flipbook_rows: flipbook.rows.clamp(1, 0xFFFF),
        uv_motion: [
            uv_scroll.x,
            uv_scroll.y,
            distortion_scroll.x,
            distortion_scroll.y,
        ],
        distortion: [
            emitter.distortion_strength.clamp(0.0, 1.0),
            emitter.refraction_strength.clamp(0.0, 0.2),
            0.0,
            0.0,
        ],
        texture_bindless: place(textures.color),
        six_way_negative_bindless: place(textures.six_way_negative),
        flipbook_motion_bindless: place(textures.flipbook_motion),
        alpha_mask_bindless: place(textures.alpha_mask),
        emission_bindless: place(textures.emission),
        distortion_mask_bindless: place(textures.distortion),
        ..Default::default()
    };
    let color_keys = emitter.color_over_life.iter().take(PARTICLE_CURVE_MAX_KEYS);
    for (index, key) in color_keys.enumerate() {
        gpu.color_key_life_fractions[index / 4][index % 4] = key.life_fraction;
        gpu.color_keys[index] = key.value.to_array();
        gpu.color_key_count += 1;
    }
    if let Some(dissolve) = &emitter.dissolve {
        gpu.dissolve_edge = dissolve
            .edge_radiance
            .extend(dissolve.edge_width.clamp(0.0, 1.0))
            .to_array();
        if textures.dissolve.is_some() {
            (gpu.dissolve_keys, gpu.dissolve_key_count) = pack_curve(&dissolve.amount);
            gpu.dissolve_mask_bindless = place(textures.dissolve);
        }
    }
    if let Some(collision) = emitter
        .collision
        .filter(|collision| collision.surface_thickness_m > 0.0)
    {
        gpu.depth_collision = [
            collision.bounce.clamp(0.0, 1.0),
            collision.friction.clamp(0.0, 1.0),
            collision.lifetime_loss.clamp(0.0, 1.0),
            collision.surface_thickness_m,
        ];
    }
    gpu
}
