use std::any::{Any, TypeId};
use std::rc::Rc;

use super::World;
use super::entities::SavedEntities;
use super::events::AnyQueue;
use super::resources::AnyResource;
use crate::pool::AnyPool;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, TypeInfo};

/// A copy of the entities (ids, generations, UUIDs, the free list), every component pool, every resource and every
/// request and message queue. Not in it: the seed, the scene name, the services.
/// Entities and UUIDs spawned after a restore come out the same again. Snapshots share what did not change between them.
pub struct Snapshot {
    entities: SavedEntities,
    pools: Vec<(&'static TypeInfo, Rc<dyn Any>)>,
    resources: Vec<(TypeId, Box<dyn AnyResource>)>,
    events: Vec<(TypeId, Box<dyn AnyQueue>)>,
}

/// Copies that a later snapshot takes over where nothing changed since, for as long as this is kept.
pub struct CopiedAhead(#[expect(dead_code, reason = "only kept alive")] Vec<Rc<dyn Any>>);

impl World {
    /// One of `part_count` parts of the component pools.
    pub fn copy_ahead(&self, part: usize, part_count: usize) -> CopiedAhead {
        let pools = self.pools.iter().skip(part).step_by(part_count);
        CopiedAhead(pools.map(AnyPool::save).collect())
    }

    pub fn capture_snapshot(&self) -> Result<Snapshot> {
        if !self.commands.borrow().is_empty() {
            return Err(Error::refused(
                "the World has commands waiting; capture between ticks",
            ));
        }
        let save = |pool: &dyn AnyPool| (pool.info(), pool.save());
        let resource = |(id, _)| Some((id, self.resources.get(id)?.copy()?));
        let queue = |(id, _)| Some((id, self.events.get(id)?.clone_box()));
        Ok(Snapshot {
            entities: self.entities.save(),
            pools: self.pools.iter().map(save).collect(),
            resources: self.resources.ids().filter_map(resource).collect(),
            events: self.events.ids().filter_map(queue).collect(),
        })
    }

    pub fn restore_snapshot(&mut self, saved: &Snapshot) -> Result<()> {
        let count = self.followers.len();
        if saved.pools.len() != count {
            return Err(Error::refused(format!(
                "the snapshot has {} component pools and the World {count}",
                saved.pools.len()
            )));
        }
        // The same type has the same description, so its address tells the types apart.
        if self
            .pools
            .iter()
            .zip(&saved.pools)
            .any(|(pool, (info, _))| !std::ptr::eq(pool.info(), *info))
        {
            return Err(Error::refused(
                "the snapshot's component pools are in another order",
            ));
        }

        let all_tunings = |world: &Self| -> Vec<Json> {
            world
                .tunings
                .iter()
                .map(|slot| world.tuning_in_play_to_json(slot.name, FieldFilter::All))
                .collect()
        };
        let tunings_before = all_tunings(self);
        for (pool, (_, saved)) in self.pools.iter_mut().zip(&saved.pools) {
            pool.restore(&**saved);
        }
        // The seed and the machine stay as they are now, and the visited count goes on.
        self.entities.restore(&saved.entities);
        for (id, _) in self.events.ids().collect::<Vec<_>>() {
            match saved.events.iter().find(|(saved_id, _)| *saved_id == id) {
                Some((_, queue)) => {
                    self.events.insert(id, queue.clone_box());
                }
                None => self
                    .events
                    .get_mut(id)
                    .into_iter()
                    .for_each(AnyQueue::clear),
            }
        }
        self.commands.take();
        self.restore_resources(saved);
        // Only a tuning the restore changed tells its readers to apply it again, as a tuning edit does.
        let tunings_after = all_tunings(self);
        for ((slot, before), after) in self
            .tunings
            .iter_mut()
            .zip(tunings_before)
            .zip(tunings_after)
        {
            slot.revision += u64::from(before != after);
        }
        Ok(())
    }

    fn restore_resources(&mut self, saved: &Snapshot) {
        for (id, _) in self.resources.ids().collect::<Vec<_>>() {
            match self.resources.get_mut(id) {
                Some(service) if service.is_service() => service.after_restore(),
                _ => self.resources.remove(id),
            }
        }
        for (id, resource) in &saved.resources {
            if let Some(copy) = resource.copy() {
                self.resources.insert(*id, copy);
            }
        }
    }
}
