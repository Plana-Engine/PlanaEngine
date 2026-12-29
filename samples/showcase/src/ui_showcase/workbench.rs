//! The Model of the workbench: a thing on a bench and the parts that are built into it one by one.

use plana_core::angle::Degrees;
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::components::Transform;
use plana_world::{Component, Reflect};

/// UI showcase: a value of the thing on the bench
#[derive(Clone, Debug, Reflect)]
pub struct BenchStat {
    /// Its text is the key stat.<Name>
    pub name: StringId,
    /// Without any part, 0 to 1
    pub value: f32,
}

/// UI showcase: a part that can be built
#[derive(Clone, Debug, Reflect)]
pub struct BenchPart {
    /// Its texts are the keys bench.<Name> and bench.<Name>.note
    pub name: StringId,
    /// In scrap
    pub cost: u32,
    pub stat: StringId,
    /// Added to the value
    pub amount: f32,
    /// How much stronger the light gets
    #[field(default = 1.0)]
    pub light_scale: f32,
    /// Where the camera looks, over the origin of the thing
    pub height_m: f32,
    #[field(default = 1.0)]
    pub distance_m: f32,
    pub yaw: Degrees,
    pub pitch: Degrees,
    pub built: bool,
}

/// UI showcase: a thing on the bench and the parts it can get
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Workbench {
    pub scrap: u32,
    /// How long the key is held
    #[field(default = 1.0)]
    pub build_sec: f32,
    pub stats: Vec<BenchStat>,
    pub parts: Vec<BenchPart>,
}

impl Workbench {
    pub(super) fn can_build(&self, part: &BenchPart) -> bool {
        !part.built && self.scrap >= part.cost
    }

    pub(super) fn build(&mut self, part: usize) {
        self.parts[part].built = true;
        self.scrap -= self.parts[part].cost;
    }

    pub(super) fn start_over(&mut self) {
        for part in &mut self.parts {
            if std::mem::take(&mut part.built) {
                self.scrap += part.cost;
            }
        }
    }

    pub(super) fn value_now(&self, stat: &BenchStat) -> f32 {
        let built = self.parts.iter().filter(|part| part.built);
        let added = built.filter(|part| part.stat == stat.name);
        added.fold(stat.value, |value, part| value + part.amount)
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Workbench>();
}
