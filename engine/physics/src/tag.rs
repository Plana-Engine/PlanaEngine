//! What a collider of Rapier carries: the entity it is of and what it is made of.

use plana_world::NamedEnum;
use plana_world::entity::EntityId;
use rapier3d_f64::prelude::Collider;

use crate::surface::SurfaceType;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Tag {
    pub entity: EntityId,
    pub surface: SurfaceType,
}

impl Tag {
    pub fn to_bits(self) -> u128 {
        let entity = u64::from(self.entity.generation) << 32 | u64::from(self.entity.index);
        (self.surface as u128) << 64 | u128::from(entity)
    }
    pub fn of(collider: &Collider) -> Self {
        let bits = collider.user_data;
        let (_, surface) = SurfaceType::ALL[(bits >> 64) as usize];
        Self {
            entity: EntityId {
                index: bits as u32,
                generation: (bits >> 32) as u32,
            },
            surface,
        }
    }
}
