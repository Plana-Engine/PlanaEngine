//! Takes entities out of the world for as long as nobody is near them, and puts them back exactly as they were.

use std::any::{Any, TypeId};
use std::collections::{BTreeMap, BTreeSet};

use super::World;
use crate::components::Name;
use crate::entity::EntityId;
use crate::pool::{AnyPool, Component, FileForm, TakenValues, taken_values};
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect as _;
use plana_core::uuid::Uuid;

/// Entities that are out of the world, with all their components. Links to them resolve to nothing until they are back
/// under the same ids and UUIDs.
pub struct ParkedEntities {
    entities: Vec<(EntityId, Uuid)>,
    /// The place of a pool, and what `AnyPool::take_out` gave.
    values: Vec<(usize, TakenValues)>,
}

impl ParkedEntities {
    pub fn with_uuids(&self) -> &[(EntityId, Uuid)] {
        &self.entities
    }
    pub fn entities(&self) -> impl Iterator<Item = EntityId> {
        self.entities.iter().map(|&(entity, _)| entity)
    }
    /// The values of all that have the component.
    pub fn values_of<T: Component>(&self) -> &[(EntityId, T)] {
        let mut pools = self.values.iter();
        let values = pools.find_map(|(_, values)| values.downcast_ref::<Vec<(EntityId, T)>>());
        values.map_or(&[], Vec::as_slice)
    }
    fn values_in(&self, pool: usize) -> Option<&TakenValues> {
        let values = self.values.iter().find(|(place, _)| *place == pool);
        values.map(|(_, values)| values)
    }
}

/// Writes parked entities to files and reads them, without the world and on any thread.
#[derive(Clone)]
pub struct ParkedFiles {
    /// By the place of the pool.
    forms: Vec<FileForm>,
}

impl ParkedFiles {
    /// By component: the place of each entity among them, and its value.
    pub fn write(&self, parked: &ParkedEntities) -> String {
        let places = parked.entities().zip(0_u32..);
        let places: BTreeMap<_, _> = places.collect();
        let mut root = Json::object();
        for (pool, values) in &parked.values {
            let form = self.forms[*pool];
            let values = (form.to_json)(&**values).into_iter();
            let values =
                values.map(|(entity, value)| Json::from(vec![places[&entity].into(), value]));
            root.set(form.component, Json::Array(values.collect()));
        }
        root.to_compact_text()
    }

    /// `entities` are those that were written, in the same order.
    pub fn read(&self, text: &[u8], entities: Vec<(EntityId, Uuid)>) -> Result<ParkedEntities> {
        let root = Json::parse(text)?;
        let mut values = Vec::new();
        for (component, of_component) in root.members() {
            let pool = self
                .forms
                .iter()
                .position(|form| form.component == component);
            let pool =
                pool.ok_or_else(|| Error::invalid(format!("unknown component '{component}'")))?;
            let mut read = Vec::with_capacity(of_component.elements().len());
            for entry in of_component.elements() {
                let [place, value] = entry.elements() else {
                    bail!("{component}: an entry holds a place and a value");
                };
                let entity = place.as_usize().and_then(|place| entities.get(place));
                let entity = entity.ok_or_else(|| {
                    Error::invalid(format!("{component}: nobody is at {place:?}"))
                })?;
                read.push((entity.0, value));
            }
            let read = (self.forms[pool].from_json)(read).context(component.clone())?;
            values.push((pool, read));
        }
        values.sort_by_key(|(pool, _)| *pool);
        Ok(ParkedEntities { entities, values })
    }

    /// Those that `before` does not have, or has with other values.
    pub fn find_changed(
        &self,
        now: &ParkedEntities,
        before: &ParkedEntities,
    ) -> BTreeSet<EntityId> {
        let known: BTreeSet<_> = before.entities().collect();
        let mut changed: BTreeSet<_> = now.entities().filter(|it| !known.contains(it)).collect();
        for (pool, form) in self.forms.iter().enumerate() {
            let read = |parked: &ParkedEntities| -> BTreeMap<EntityId, String> {
                let values = parked.values_in(pool);
                let values = values.map(|values| (form.to_json)(&**values));
                let values = values.into_iter().flatten();
                // As text, 0 is not -0.
                values
                    .map(|(entity, value)| (entity, value.to_compact_text()))
                    .collect()
            };
            let (now_values, before_values) = (read(now), read(before));
            let differs = |entity: &EntityId| now_values.get(entity) != before_values.get(entity);
            changed.extend(now.entities().filter(differs));
        }
        changed
    }

    /// Only those of them that are picked.
    #[must_use]
    pub fn pick(
        &self,
        parked: &ParkedEntities,
        is_picked: &dyn Fn(EntityId) -> bool,
    ) -> ParkedEntities {
        let entities = parked.entities.iter().copied();
        let entities = entities.filter(|&(entity, _)| is_picked(entity)).collect();
        self.join(entities, &[(parked, is_picked)])
    }

    /// `entities` as `before` has them, where `changed` does not.
    #[must_use]
    pub fn put_changes_on(
        &self,
        before: &ParkedEntities,
        changed: &ParkedEntities,
        entities: Vec<(EntityId, Uuid)>,
    ) -> ParkedEntities {
        let changes: BTreeSet<_> = changed.entities().collect();
        let wanted: BTreeSet<_> = entities.iter().map(|&(entity, _)| entity).collect();
        let stays = |entity: EntityId| wanted.contains(&entity) && !changes.contains(&entity);
        self.join(entities, &[(before, &stays), (changed, &|_| true)])
    }

    fn join(
        &self,
        entities: Vec<(EntityId, Uuid)>,
        from: &[(&ParkedEntities, &dyn Fn(EntityId) -> bool)],
    ) -> ParkedEntities {
        let pools = self.forms.iter().enumerate();
        let values = pools.filter_map(|(pool, form)| {
            let of_pool = from.iter().filter_map(|(parked, is_picked)| {
                Some((&**parked.values_in(pool)? as &dyn Any, *is_picked))
            });
            let of_pool: Vec<_> = of_pool.collect();
            (!of_pool.is_empty()).then(|| (pool, (form.pick)(&of_pool)))
        });
        ParkedEntities {
            values: values.collect(),
            entities,
        }
    }

    /// Which components they have.
    pub fn components_of(&self, parked: &ParkedEntities) -> Vec<&'static str> {
        let pools = parked.values.iter();
        pools.map(|(pool, _)| self.forms[*pool].component).collect()
    }

    /// Another text once a component is written or begins in another way.
    pub fn describe(&self) -> String {
        let forms = self.forms.iter();
        let forms = forms.map(|form| {
            format!(
                "{} {}\n",
                form.component,
                (form.default_json)().to_compact_text()
            )
        });
        forms.collect()
    }
}

impl World {
    pub fn parked_files(&self) -> ParkedFiles {
        ParkedFiles {
            forms: self.pools.iter().map(AnyPool::file_form).collect(),
        }
    }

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

    /// An entity that comes into the world with the first `unpark` of its values. `None` when the UUID is in use.
    pub fn spawn_parked(&mut self, uuid: Uuid) -> Option<EntityId> {
        let entity = self.entities.spawn(uuid)?;
        self.entities.set_parked(entity, true);
        Some(entity)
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
            let form = self.pools.at(*place).file_form();
            let component = form.component;
            for (entity, value) in (form.to_json)(&**values) {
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
