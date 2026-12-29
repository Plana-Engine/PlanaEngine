//! Takes entities out of the world for as long as nobody is near them, and puts them back exactly as they were.

use std::any::{Any, TypeId};
use std::collections::{BTreeMap, BTreeSet};

use super::World;
use crate::components::Name;
use crate::entity::EntityId;
use crate::pool::{Component, taken_values};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect as _};
use plana_core::uuid::Uuid;

/// Entities that are out of the world, with all their components. Links to them resolve to nothing until they are back
/// under the same ids and UUIDs.
pub struct ParkedEntities {
    entities: Vec<(EntityId, Uuid)>,
    /// The place of a pool, and what `AnyPool::take_out` gave.
    values: Vec<(usize, Box<dyn Any>)>,
}

impl ParkedEntities {
    pub fn entities(&self) -> impl Iterator<Item = EntityId> {
        self.entities.iter().map(|&(entity, _)| entity)
    }
}

impl World {
    /// Of living entities; what hangs under one of them has to be given too.
    #[must_use = "the entities are nowhere else"]
    pub fn park(&mut self, entities: &[EntityId]) -> ParkedEntities {
        let uuid_of = |&entity: &EntityId| (entity, self.entities.expect_uuid(entity));
        let with_uuids = entities.iter().map(uuid_of).collect();
        let pools = self.pools.iter_mut().enumerate();
        let values = pools
            .filter_map(|(place, pool)| Some((place, pool.take_out(entities)?)))
            .collect();
        for &entity in entities {
            self.entities.set_parked(entity, true);
        }
        ParkedEntities {
            entities: with_uuids,
            values,
        }
    }

    pub fn unpark(&mut self, parked: &ParkedEntities) {
        for entity in parked.entities() {
            self.entities.set_parked(entity, false);
        }
        for (place, values) in &parked.values {
            self.pools.at_mut(*place).put_back(&**values);
        }
    }

    pub fn are_any_with<T: Component>(&self, parked: &ParkedEntities) -> bool {
        let pool = self.pools.place(TypeId::of::<T>());
        parked.values.iter().any(|(place, _)| Some(*place) == pool)
    }

    /// Those of them that have the component.
    pub fn list_parked_with<T: Component>(&self, parked: &ParkedEntities) -> Vec<Uuid> {
        let pool = self.pools.place(TypeId::of::<T>());
        let values = parked.values.iter().find(|(place, _)| Some(*place) == pool);
        let holders = values.map(|(_, values)| taken_values::<T>(&**values));
        let holders: BTreeSet<_> = holders.into_iter().flatten().map(|it| it.0).collect();
        let entities = parked.entities.iter();
        entities
            .filter(|(entity, _)| holders.contains(entity))
            .map(|&(_, uuid)| uuid)
            .collect()
    }

    /// Each of them as `entity_to_json` writes it with all fields while it is in the world.
    pub fn parked_to_json(&self, parked: &ParkedEntities) -> Vec<Json> {
        let mut names = BTreeMap::new();
        let mut components: BTreeMap<EntityId, Json> = BTreeMap::new();
        for (place, values) in &parked.values {
            let pool = self.pools.at(*place);
            let component = pool.info().name;
            for (entity, value) in pool.taken_to_json(&**values, FieldFilter::All) {
                if component == Name::NAME {
                    names.insert(entity, value["name"].clone());
                } else {
                    let of_entity = components.entry(entity).or_insert_with(Json::object);
                    of_entity.set(component, value);
                }
            }
        }
        let entry = |&(entity, uuid): &(EntityId, Uuid)| {
            json_object! {
                "uuid": uuid.to_string(),
                "name": names.remove(&entity).unwrap_or_else(|| Json::from("")),
                "components": components.remove(&entity).unwrap_or_else(Json::object),
            }
        };
        parked.entities.iter().map(entry).collect()
    }
}
