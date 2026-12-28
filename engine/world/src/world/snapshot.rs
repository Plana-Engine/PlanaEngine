use super::World;
use super::entities::Entities;
use super::events::AnyQueue;
use super::resources::Kept;
use super::table::ItemId;
use crate::pool::AnyPool;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;

/// A copy of the entities (ids, generations, UUIDs, the free list), every component pool, every resource, every request
/// and message queue and the state of every service. Not in it: the seed, the scene name.
/// Entities and UUIDs spawned after a restore come out the same again.
pub struct Snapshot {
    entities: Entities,
    pools: Vec<Box<dyn AnyPool>>,
    resources: Vec<(ItemId, Kept)>,
    events: Vec<(ItemId, Box<dyn AnyQueue>)>,
}

fn refused<T>(message: impl Into<String>) -> Result<T> {
    Err(Error::new(ErrorCode::Refused, message))
}

impl World {
    pub fn capture_snapshot(&self) -> Result<Snapshot> {
        if !self.commands.borrow().is_empty() {
            return refused("the World has commands waiting; capture between ticks");
        }
        let resource = |(id, _)| Some(self.resources.get(id)?.capture().map(|kept| (id, kept)));
        let queue = |(id, _)| Some((id, self.events.get(id)?.clone_box()));
        Ok(Snapshot {
            entities: self.entities.clone(),
            pools: self.pools.iter().map(AnyPool::clone_full).collect(),
            resources: self
                .resources
                .ids()
                .filter_map(resource)
                .collect::<Result<_>>()?,
            events: self.events.ids().filter_map(queue).collect(),
        })
    }

    pub fn restore_snapshot(&mut self, saved: &Snapshot) -> Result<()> {
        let count = self.followers.len();
        if saved.pools.len() != count {
            return refused(format!(
                "the snapshot has {} component pools and the World {count}",
                saved.pools.len()
            ));
        }
        // The same type has the same description, so its address tells the types apart.
        if self
            .pools
            .iter()
            .zip(&saved.pools)
            .any(|(pool, saved)| !std::ptr::eq(pool.info(), saved.info()))
        {
            return refused("the snapshot's component pools are in another order");
        }
        let is_gone = |&(id, ref kept): &(ItemId, Kept)| {
            matches!(kept, Kept::Service(_)) && self.resources.get(id).is_none()
        };
        if saved.resources.iter().any(is_gone) {
            return refused("an engine service of the snapshot is not in the World");
        }

        let all_tunings = |world: &Self| -> Vec<Json> {
            world
                .tunings
                .iter()
                .map(|slot| world.tuning_to_json(slot.name, FieldFilter::All))
                .collect()
        };
        let tunings_before = all_tunings(self);
        for (pool, saved) in self.pools.iter_mut().zip(&saved.pools) {
            pool.restore_from(&**saved);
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
        self.restore_resources(saved)?;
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

    fn restore_resources(&mut self, saved: &Snapshot) -> Result<()> {
        for (id, _) in self.resources.ids().collect::<Vec<_>>() {
            let is_kept = saved.resources.iter().any(|(saved_id, _)| *saved_id == id);
            let is_data = self
                .resources
                .get(id)
                .is_some_and(|resource| !resource.is_service());
            if !is_kept && is_data {
                self.resources.remove(id);
            }
        }
        for (id, kept) in &saved.resources {
            if let Some(current) = self.resources.get_mut(*id) {
                current.restore(kept)?;
            } else if let Kept::Data(data) = kept
                && let Kept::Data(copy) = data.capture()?
            {
                self.resources.insert(*id, copy);
            }
        }
        Ok(())
    }
}
