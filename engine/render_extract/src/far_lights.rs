//! What is left from afar of the lights in the parked parts of a level.

use plana_asset::format::MeshEmission;
use plana_core::math::Vec3;
use plana_render::scene::{LightGlow, LocalLight, LocalLightShape, SpotLight as SpotShape};
use plana_world::components::{
    GlobalTransform, MaterialOverride, Mesh, PointLight, RectLight, SpotLight,
};
use plana_world::entity::EntityId;
use plana_world::light_units::{candela_from_lumens, nits_from_lumens};
use plana_world::world::World;

use crate::lights::{Emitter, color_of, find_glowing_mesh};

/// As they are for a camera exposure of 1. A light that is off has neither.
#[derive(Default)]
pub struct FarLight {
    pub light: Option<LocalLight>,
    pub glow: Option<LightGlow>,
    /// The entity of the small mesh that the glow stands for.
    pub source: Option<EntityId>,
}

/// The light of an entity. A mesh that it shines from becomes a glow when it is no larger than `largest_glow_m`.
pub fn describe_far_light(
    world: &World,
    entity: EntityId,
    largest_glow_m: f32,
    mut measure_mesh: impl FnMut(&str) -> Option<(f32, MeshEmission)>,
) -> Option<FarLight> {
    let place = world.get::<GlobalTransform>(entity)?;
    let point = world.get::<PointLight>(entity);
    let spot = world.get::<SpotLight>(entity);
    let rect = world.get::<RectLight>(entity);
    let emitter = point
        .map(|light| Emitter::point(place, light))
        .or_else(|| spot.map(|light| Emitter::spot(place, light)))
        .or_else(|| rect.map(|light| Emitter::rect(place, light)))?;

    let source = emitter.source_mesh.and_then(|source| {
        let source = world.entities().resolve(source)?;
        let source_place = world.get::<GlobalTransform>(source)?;
        let material = world.get::<MaterialOverride>(source);
        let mesh = world.get::<Mesh>(source)?;
        let (path, scale) = find_glowing_mesh(mesh, source_place, material).ok()?;
        let (size_m, emission) = measure_mesh(path)?;
        let size_m = size_m * scale;
        (size_m <= largest_glow_m).then_some((source, source_place, size_m, emission))
    });
    let mut far = FarLight {
        source: source.map(|(source, ..)| source),
        ..FarLight::default()
    };
    if !emitter.is_on() || !world.is_shown(entity) {
        return Some(far);
    }
    let mut color = emitter.color;
    if let Some((source, place, size_m, emission)) = source {
        color *= color_of(&emission).0;
        far.glow = world.is_shown(source).then(|| LightGlow {
            position: place.position,
            intensity: color * candela_from_lumens(emitter.intensity_lm),
            size_m,
        });
    }
    far.light = Some(LocalLight {
        direction: place.forward(),
        right: place.right(),
        range_m: emitter.range_m,
        volumetric_scale: 0.0,
        ..to_every_eye(&emitter, place, color)
    });
    Some(far)
}

/// Its shape, color and intensity. From afar a rectangle lights as a wide spot, or as a point when both sides shine.
fn to_every_eye(emitter: &Emitter, place: &GlobalTransform, color: Vec3) -> LocalLight {
    const WIDEST_CONE_RADIANS: f32 = 1.55;
    let lumens = emitter.intensity_lm;
    let (shape, intensity) = match &emitter.shape {
        LocalLightShape::Spot(spot) => {
            let shape = SpotShape {
                toon_key_light: false,
                ..spot.clone()
            };
            (LocalLightShape::Spot(shape), candela_from_lumens(lumens))
        }
        LocalLightShape::Rect {
            two_sided: false, ..
        } => {
            let shape = SpotShape {
                outer_cone_radians: WIDEST_CONE_RADIANS,
                ..SpotShape::default()
            };
            // Of 1 square meter, as the area makes no difference.
            (LocalLightShape::Spot(shape), nits_from_lumens(lumens, 1.0))
        }
        LocalLightShape::Point | LocalLightShape::Rect { .. } => {
            (LocalLightShape::Point, candela_from_lumens(lumens))
        }
    };
    LocalLight {
        color,
        intensity,
        ..LocalLight::new(shape, place.position)
    }
}
