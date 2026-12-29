//! The Model of the bag: what the player carries. The things lie on the desk of the scene as entities with a `BagItem`. Three screens in
//! three looks (minimal, document, poster) bind the same `BagViewModel`: a look is content, not code.

use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::components::Transform;
use plana_world::{Component, Reflect};

/// UI showcase: a thing the player carries
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct BagItem {
    /// Place in the list, from 0
    pub order: u32,
    /// Its texts are the keys item.<Kind> and item.<Kind>.note
    pub kind: StringId,
    /// Its text is the key sort.<Sort>
    pub sort: StringId,
    #[field(default = 1)]
    pub count: u32,
    /// Of one
    pub weight_kg: f32,
    /// Where its name is shown, from the thing itself
    pub label_offset_m: Vec3,
}

/// UI showcase: the bag
#[derive(Clone, Debug, Reflect, Component)]
pub struct Bag {
    pub limit_kg: f32,
}

impl BagItem {
    /// Of all of them together
    pub fn total_kg(&self) -> f32 {
        self.weight_kg * self.count as f32
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<BagItem>();
    types.component::<Bag>();
}
