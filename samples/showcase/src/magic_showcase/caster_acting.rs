//! How the mage acts while it casts: its hands rise, gather the light and push the bolt away.

use plana_anim::components::HandIk;
use plana_core::math::Vec3;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::entity::EntityRef;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::{Component, Reflect};

use super::smooth_ramp;
use super::spell_cast::{SpellCaster, cast_spells};

/// Showcase: the hands of a character follow the cast of this SpellCaster
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SpellCaster))]
pub struct CasterHands {
    /// Character with a HandIk
    pub body: Option<EntityRef>,
    /// Where the right hand is held, in the body's model space
    pub right_hand_m: Vec3,
    pub left_hand_m: Vec3,
    #[field(default = 0.5)]
    pub raise_sec: f32,
    /// How far the hands draw back until the release
    pub draw_m: f32,
    /// How far the hands push forward at the release
    pub push_m: f32,
    #[field(default = 0.1)]
    pub push_sec: f32,
    #[field(default = 0.5)]
    pub lower_delay_sec: f32,
    #[field(default = 0.7)]
    pub lower_sec: f32,
}

impl CasterHands {
    /// The hands rise, draw back while the light gathers and push forward as the bolt leaves.
    fn pose(&self, caster: &SpellCaster, hands: &mut HandIk) {
        let cast_sec = caster.time_sec - caster.first_cast_sec;
        let after_release_sec = cast_sec - caster.release_sec;
        let raise = smooth_ramp(0.5 + cast_sec / self.raise_sec);
        let lower = 1.0 - smooth_ramp((after_release_sec - self.lower_delay_sec) / self.lower_sec);
        let draw = smooth_ramp(cast_sec / caster.release_sec);
        let push = smooth_ramp(1.0 + after_release_sec / self.push_sec);
        let offset = Vec3::NEG_Z * (self.push_m * push - self.draw_m * draw * (1.0 - push));
        hands.right_target_model_m = self.right_hand_m + offset;
        hands.left_target_model_m = self.left_hand_m + offset;
        hands.weight = raise * lower;
    }
}

fn pose_caster_hands(
    entities: &Entities,
    casters: Query<(&SpellCaster, &CasterHands)>,
    mut bodies: Query<&mut HandIk>,
) {
    for (caster, acting) in &casters {
        let body = entities.resolve(&acting.body);
        if let Some(hands) = body.and_then(|body| bodies.get_mut(body)) {
            acting.pose(caster, hands);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<CasterHands>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::PrePhysics, pose_caster_hands)
        .after(cast_spells);
}
