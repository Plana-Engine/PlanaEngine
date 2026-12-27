use std::sync::Arc;

use plana_asset::water_flow::RiverBanks;
use plana_core::math::{Vec3, lerp, mix};
use plana_core::string_id::StringId;
use plana_render::scene::{
    Decal, ObjectShape, RenderScene, SceneObject, Sea as RenderSea, SeaPatch, SeaPoint,
    SeaShore as RenderSeaShore, WaterContact, WaterStep,
};
use plana_water::components::{RiverRuntime, Sea, SeaRuntime, SeaShoreRuntime};
use plana_water::contacts::WaterContacts;
use plana_water::sea_waves::{PATCH_COUNT, SeaSurface, SeaWavePatch};
use plana_world::SystemParam;
use plana_world::components::GlobalTransform;
use plana_world::query::Query;
use plana_world::world::params::Res;

use crate::frame::{Frame, Shown, each_visible, placement_of};
use crate::meshes::ObjectMaker;

const _: () = assert!(SeaPatch::CELLS == SeaWavePatch::CELLS && PATCH_COUNT == 3);

#[derive(SystemParam)]
pub(crate) struct Water<'w> {
    contacts: Option<Res<'w, WaterContacts>>,
    rivers: Shown<'w, RiverRuntime>,
    seas: Shown<'w, Sea>,
    moving_seas: Query<'w, &'static SeaRuntime>,
    shores: Query<'w, (&'static SeaShoreRuntime, &'static GlobalTransform)>,
}

impl Water<'_> {
    pub fn extract_contacts(&self, scene: &mut RenderScene) {
        let Some(contacts) = &self.contacts else {
            return;
        };
        let steps = contacts.recent_steps.iter().map(|step| WaterStep {
            tick: step.tick,
            delta_sec: step.delta_sec,
            contacts: step
                .contacts
                .iter()
                .map(|contact| WaterContact {
                    center: contact.center,
                    moved_m: contact.moved_m,
                    water_velocity_mps: contact.water_velocity_mps,
                    surface_y: contact.surface_y,
                    half_width_m: contact.half_width_m,
                    half_height_m: contact.half_height_m,
                })
                .collect(),
        });
        scene.water_steps = steps.collect();
    }

    pub fn extract_river_banks(&self, frame: &Frame, scene: &mut RenderScene) {
        for (entity, place, river) in each_visible!(self.rivers) {
            if let Some(banks) = river.flow.as_ref().and_then(|flow| flow.banks.as_ref()) {
                let place = frame.drawn_at(entity, place);
                scene.decals.push(damp_banks(banks, &place));
            }
        }
    }

    /// Draws one sea: the first that is visible.
    pub fn extract_sea(&self, frame: &Frame, make: &mut ObjectMaker) {
        for (entity, place, sea) in each_visible!(self.seas) {
            let Some(moving) = self.moving_seas.get(entity) else {
                continue;
            };
            let Some(surface) = moving.surface.as_ref().filter(|_| sea.material.is_set()) else {
                continue;
            };
            if make.scene.sea.is_some() {
                let name = frame.name_of(entity);
                make.problems.report(format!(
                    "Sea '{name}' is not drawn: a scene shows one sea at a time"
                ));
                continue;
            }
            make.scene.sea = Some(RenderSea {
                time_sec: frame.drawn_time_sec(),
                half_extents_xz_m: sea.half_extents_xz_m,
                patches: blend_patches(
                    moving.tick_before.as_deref(),
                    surface,
                    frame.alpha() as f32,
                ),
                shore: self.shore_of(frame, moving),
            });
            let place = frame.drawn_at(entity, place);
            let id = entity.to_bits();
            let mut object = SceneObject {
                material: Some(StringId::new(sea.material.as_str())),
                wait_for_assets: make.assets.wait,
                cast_shadows: false,
                ..SceneObject::new(id, ObjectShape::Sea, placement_of(&place))
            };
            make.motion.track(&mut object, 0);
            make.scene.objects.push(object);
        }
    }

    fn shore_of(&self, frame: &Frame, sea: &SeaRuntime) -> Option<RenderSeaShore> {
        let beach = frame.entities.resolve(&sea.beach)?;
        let (shore, place) = self.shores.get(beach)?;
        let waves = sea.waves.as_ref()?.shore_waves();
        Some(RenderSeaShore {
            map: shore.map.clone()?,
            position: place.position,
            rotation: place.rotation,
            wave_height_m: waves.height_m,
            wave_period_sec: waves.period_sec,
        })
    }
}

fn blend_patches(before: Option<&SeaSurface>, now: &SeaSurface, alpha: f32) -> [SeaPatch; 3] {
    let from = before.filter(|_| alpha < 1.0).unwrap_or(now);
    std::array::from_fn(|index| {
        let (before, now) = (&from.patches[index], &now.patches[index]);
        let points = before.points.iter().zip(&now.points);
        let points = points.map(|(before, now)| SeaPoint {
            offset_m: mix(before.offset_m, now.offset_m, alpha),
            velocity_mps: mix(before.velocity_mps, now.velocity_mps, alpha),
            slope: mix(before.slope, now.slope, alpha),
            foam: lerp(before.foam, now.foam, alpha),
        });
        SeaPatch {
            size_m: now.size_m,
            points: points.collect(),
        }
    })
}

fn damp_banks(banks: &Arc<RiverBanks>, place: &GlobalTransform) -> Decal {
    const DAMP_RATIO: f32 = 0.4;
    let center_m = (banks.min_m + banks.max_m) * 0.5 * place.scale;
    let half_size_m = ((banks.max_m - banks.min_m) * place.scale).abs() * 0.5;
    Decal {
        position: place.position.translated(place.rotation * center_m),
        right: place.right(),
        up: place.forward(),
        forward: -place.up(),
        half_extents_m: Vec3::new(half_size_m.x, half_size_m.z, half_size_m.y),
        opacity: 0.0,
        wetness_ratio: DAMP_RATIO,
        banks: Some(banks.clone()),
        ..Decal::default()
    }
}
