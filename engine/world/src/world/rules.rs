//! Which components need or exclude each other, and how deep parents may go.

use std::collections::{BTreeSet, HashSet};

use super::{MAX_PARENT_DEPTH, World};
use crate::changes::Changing;
use crate::components::ChildOf;
use crate::entity::EntityId;
use crate::pool::AnyPool;
use plana_core::bail;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::uuid::Uuid;

fn join_to(text: &mut String, separator: &str, addition: &str) {
    if !text.is_empty() {
        text.push_str(separator);
    }
    text.push_str(addition);
}

fn fail_with(errors: String) -> Result<()> {
    if errors.is_empty() {
        Ok(())
    } else {
        Err(Error::invalid(errors))
    }
}

impl World {
    pub(super) fn component_names(&self, entity: EntityId) -> BTreeSet<&'static str> {
        self.pools_of(entity)
            .iter()
            .map(|pool| pool.info().name)
            .collect()
    }

    /// Whether an entity may hold these components.
    pub(super) fn check_rules(&self, held: &BTreeSet<&str>) -> Result<()> {
        let mut missing = String::new();
        let mut conflicts = BTreeSet::new();
        for &name in held {
            let Some(pool) = self.pool_by_name(name) else {
                continue;
            };
            let info = pool.info();
            let lacking: Vec<_> = info
                .required_components
                .iter()
                .copied()
                .filter(|required| !held.contains(required))
                .collect();
            if !lacking.is_empty() {
                join_to(
                    &mut missing,
                    "; ",
                    &format!("{name} needs {}", lacking.join(", ")),
                );
            }
            for &other in info
                .conflicting_components
                .iter()
                .filter(|other| held.contains(*other))
            {
                conflicts.insert((name.min(other), name.max(other)));
            }
        }
        let mut errors = missing;
        if !errors.is_empty() {
            errors.push_str(" (add the missing components in the same edit, or remove the components that need them)");
        }
        for (first, second) in conflicts {
            let conflict = format!(
                "{first} conflicts with {second} (an entity holds only one of them: remove one)"
            );
            join_to(&mut errors, "; ", &conflict);
        }
        fail_with(errors)
    }

    /// The same for a living entity, or a new one, once `added` came and `removed` went.
    pub fn check_rules_after(
        &self,
        entity: Option<EntityId>,
        added: &Json,
        removed: &[String],
    ) -> Result<()> {
        let mut held: BTreeSet<&str> = entity
            .map(|entity| self.component_names(entity))
            .unwrap_or_default();
        held.extend(added.members().keys().map(String::as_str));
        held.retain(|name| !removed.iter().any(|gone| gone == name));
        self.check_rules(&held)
    }

    /// The failure names every entity that breaks a rule, one per line.
    pub fn check_all_rules(&self) -> Result<()> {
        self.check_rules_of(self.entities.all())
    }

    fn check_rules_of(&self, entities: impl IntoIterator<Item = EntityId>) -> Result<()> {
        let mut report = String::new();
        for entity in entities {
            if let Err(errors) = self.check_rules(&self.component_names(entity)) {
                let uuid = self.entities.expect_uuid(entity);
                join_to(
                    &mut report,
                    "\n",
                    &format!("entity {uuid} ({}): {errors}", self.name_of(entity)),
                );
            }
        }
        fail_with(report)
    }

    /// The same for the entities whose components came or went since the last call.
    pub fn recheck_rules(&mut self) -> Result<()> {
        let members: Vec<_> = self.pools.iter().map(AnyPool::members).collect();
        let revision = members.iter().map(|members| members.revision()).sum();
        if std::mem::replace(&mut self.checked_revision, revision) == revision {
            return Ok(());
        }
        let sources: Vec<_> = (members.iter().copied())
            .map(|members| members as &dyn Changing)
            .collect();
        let changed = self.checked_changes.take_changed(&sources);
        let entities = self.query::<EntityId>();
        self.check_rules_of(changed.iter().flat_map(|&block| entities.iter_in(block)))
    }

    /// The first component of the entity that only works without a parent.
    pub fn find_root_only(&self, entity: EntityId) -> Option<&'static str> {
        self.pools
            .iter()
            .find(|pool| pool.info().root_only && pool.contains(entity))
            .map(|pool| pool.info().name)
    }
    pub fn find_root_only_in(&self, components: &Json) -> Option<&'static str> {
        let pools = components
            .members()
            .keys()
            .filter_map(|name| self.pool_by_name(name));
        pools
            .map(AnyPool::info)
            .find(|info| info.root_only)
            .map(|info| info.name)
    }

    /// Whether an entity with these components can hang under the parent.
    pub(super) fn check_hanging(
        &self,
        entity: EntityId,
        held: &BTreeSet<&str>,
        parent: Uuid,
    ) -> Result<()> {
        let mut pools = held.iter().filter_map(|name| self.pool_by_name(name));
        let root_only = pools.find(|pool| pool.info().root_only);
        check_root_only(root_only.map(|pool| pool.info().name))?;
        self.check_parent(entity, parent)
    }
    /// Whether the entity can hang where it hangs. What hangs under it is asked about by itself.
    pub fn check_own_parent(&self, entity: EntityId) -> Result<()> {
        let link = self.get::<ChildOf>(entity);
        let Some(parent) = link.and_then(|link| link.parent) else {
            return Ok(());
        };
        check_root_only(self.find_root_only(entity))?;
        self.count_ancestors(self.entities.uuid(entity), parent.id)
            .map(|_| ())
    }

    /// Whether the entity can hang under the parent.
    pub fn check_parent(&self, entity: EntityId, parent: Uuid) -> Result<()> {
        check_depth(
            self.count_ancestors(self.entities.uuid(entity), parent)?,
            self.subtree_height(entity),
        )
    }

    /// The same for an entity still to be made, with `height` levels of descendants.
    pub fn check_parent_of_new(&self, parent: Uuid, height: u32) -> Result<()> {
        check_depth(self.count_ancestors(None, parent)?, height)
    }

    fn count_ancestors(&self, entity: Option<Uuid>, parent: Uuid) -> Result<u32> {
        let mut ancestors = 0;
        let mut next = Some(parent);
        while let Some(current) = next {
            if Some(current) == entity {
                bail!("ChildOf.parent would make the entity its own ancestor (cycle)");
            }
            ancestors += 1;
            if ancestors > MAX_PARENT_DEPTH {
                bail!(
                    "ChildOf chain is deeper than {MAX_PARENT_DEPTH} levels (World::SyncTransforms stops there)"
                );
            }
            let Some(ancestor) = self.entities.find_by_uuid(current) else {
                bail!("ChildOf.parent '{current}' is not an alive entity");
            };
            let link = self.get::<ChildOf>(ancestor);
            next = link.and_then(|link| link.parent).map(|parent| parent.id);
        }
        Ok(ancestors)
    }

    fn subtree_height(&self, entity: EntityId) -> u32 {
        let mut level: HashSet<Uuid> = self.entities.uuid(entity).into_iter().collect();
        let mut height = 0;
        while height <= MAX_PARENT_DEPTH && !level.is_empty() {
            let children = self
                .query::<(EntityId, &ChildOf)>()
                .into_iter()
                .filter(|(_, link)| link.parent.is_some_and(|parent| level.contains(&parent.id)));
            level = children
                .filter_map(|(child, _)| self.entities.uuid(child))
                .collect();
            height += u32::from(!level.is_empty());
        }
        height
    }
}

fn check_root_only(component: Option<&str>) -> Result<()> {
    if let Some(component) = component {
        bail!("its {component} component only works on an entity without a parent");
    }
    Ok(())
}

fn check_depth(ancestors: u32, height: u32) -> Result<()> {
    if ancestors + height > MAX_PARENT_DEPTH {
        bail!(
            "ChildOf.parent puts the entity's deepest descendant more than {MAX_PARENT_DEPTH} levels deep \
             (World::SyncTransforms stops there)"
        );
    }
    Ok(())
}
