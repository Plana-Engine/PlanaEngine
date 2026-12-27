use plana_core::angle::{Degrees, Radians};
use plana_core::math::Vec3;
use plana_render::scene::{
    Decal as RenderDecal, GiVolume as RenderGiVolume, ReflectionProbe as RenderReflectionProbe,
    RenderScene,
};
use plana_world::SystemParam;
use plana_world::components::{Decal, GiVolume, GlobalTransform, ReflectionProbe};

use crate::frame::{Frame, Shown, each_visible, has_volume};

#[derive(SystemParam)]
pub(crate) struct DecalsAndProbes<'w> {
    decals: Shown<'w, Decal>,
    probes: Shown<'w, ReflectionProbe>,
    volumes: Shown<'w, GiVolume>,
}

impl DecalsAndProbes<'_> {
    pub fn extract(&self, frame: &Frame, scene: &mut RenderScene) {
        for (entity, place, decal) in each_visible!(self.decals) {
            let half_extents_m = (decal.size_m * place.scale).abs() * 0.5;
            if has_volume(half_extents_m) {
                let place = frame.drawn_at(entity, place);
                scene
                    .decals
                    .push(render_decal(decal, &place, half_extents_m));
            }
        }
        for (entity, place, probe) in each_visible!(self.probes) {
            if has_volume(probe.half_extents_m) {
                scene.reflection_probes.push(RenderReflectionProbe {
                    entity_id: entity.to_bits(),
                    position: place.position,
                    half_extents_m: probe.half_extents_m,
                    blend_distance_m: probe.blend_distance_m.max(0.0),
                    recapture_serial: probe.recapture_serial,
                });
            }
        }
        for (entity, place, volume) in each_visible!(self.volumes) {
            if has_volume(volume.half_extents_m) && volume.probe_spacing_m > 0.0 {
                scene.gi_volumes.push(RenderGiVolume {
                    entity_id: entity.to_bits(),
                    position: place.position,
                    half_extents_m: volume.half_extents_m,
                    probe_spacing_m: volume.probe_spacing_m,
                });
            }
        }
    }
}

fn render_decal(decal: &Decal, place: &GlobalTransform, half_extents_m: Vec3) -> RenderDecal {
    let cosine = |angle: f32| Radians::from(Degrees(angle)).0.cos();
    let fade_end_deg = decal.fade_end_angle_deg.0.clamp(0.0, 90.0);
    let fade_start_deg = decal.fade_start_angle_deg.0.max(0.0).min(fade_end_deg);
    RenderDecal {
        position: place.position,
        right: place.right(),
        up: place.up(),
        forward: place.forward(),
        half_extents_m,
        base_color_texture: decal.base_color_texture_path.to_option(),
        color: decal.color.max(Vec3::ZERO),
        opacity: decal.opacity.clamp(0.0, 1.0),
        roughness: decal.roughness.clamp(0.0, 1.0),
        roughness_blend: decal.roughness_blend.clamp(0.0, 1.0),
        wetness_ratio: decal.wetness_ratio.clamp(0.0, 1.0),
        cos_fade_start: cosine(fade_start_deg),
        cos_fade_end: cosine(fade_end_deg),
        sort_order: decal.sort_order,
        banks: None,
    }
}
