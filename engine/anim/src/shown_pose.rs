//! The pose that an entity shows, for everything outside the animation.

use plana_asset::humanoid::Avatar;
use plana_core::math::Mat4;
use plana_world::SystemParam;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::{Entities, World};

use crate::components::LeaderPose;
use crate::runtime::{MorphWeight, SkinnedMeshRuntime};

/// How many leaders may follow each other. The limit ends a ring of followers, which has no pose to show.
const MAX_LEADERS: usize = 8;

#[derive(SystemParam)]
pub struct ShownPoses<'w> {
    entities: &'w Entities,
    leaders: Query<'w, &'static LeaderPose>,
    shown: Query<'w, &'static SkinnedMeshRuntime>,
}

impl<'w> ShownPoses<'w> {
    pub fn of(world: &'w World) -> Self {
        Self {
            entities: world.entities(),
            leaders: world.query(),
            shown: world.query(),
        }
    }

    /// The entity itself, or the one whose pose it shows.
    pub fn owner(&self, entity: EntityId) -> EntityId {
        let mut owner = entity;
        for _ in 0..MAX_LEADERS {
            let shows_leader = self
                .shown
                .get(owner)
                .is_some_and(|own| own.shows_leader_pose);
            let leader = self
                .leaders
                .get(owner)
                .filter(|_| shows_leader)
                .and_then(|follower| self.entities.resolve(&follower.leader));
            match leader {
                Some(leader) if leader != owner => owner = leader,
                _ => break,
            }
        }
        owner
    }

    pub fn find(&self, entity: EntityId) -> Option<&'w SkinnedMeshRuntime> {
        self.shown.find(self.owner(entity))
    }

    /// Nothing for an entity without a pose, as for the others below.
    pub fn model_matrices(&self, entity: EntityId) -> &'w [Mat4] {
        self.find(entity).map_or(&[], |shown| &shown.model_matrices)
    }
    pub fn skinning_matrices(&self, entity: EntityId) -> &'w [Mat4] {
        self.find(entity)
            .map_or(&[], |shown| shown.skinning_matrices.matrices())
    }
    pub fn morph_weights(&self, entity: EntityId) -> &'w [MorphWeight] {
        self.find(entity).map_or(&[], |shown| &shown.morph_weights)
    }
    pub fn avatar(&self, entity: EntityId) -> Option<&'w Avatar> {
        self.find(entity)?.avatar.as_deref()
    }
}
