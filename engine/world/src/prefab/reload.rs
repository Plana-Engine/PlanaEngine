//! Brings the changes of a prefab file into the instances that live in a world.

use std::rc::Rc;

use super::{InstanceEntity, Prefab, PrefabLibrary, PrefabTemplate};
use crate::components::{ChildOf, Name, Transform};
use crate::entity::{EntityId, EntityRef};
use crate::links::{find_component_changes, leave_out_removed_components, parent_of_entry};
use crate::world::World;
use plana_core::asset_path::PrefabPath;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;

fn invalid(error: Error) -> Error {
    Error::invalid(error.message)
}

fn has(entities: &[InstanceEntity], uuid: Uuid) -> bool {
    entities.iter().any(|entity| entity.uuid == uuid)
}

impl World {
    /// Returns the scene's own entities that hung under a part the prefab no longer has, and hang higher up now.
    pub fn reload_prefab(&mut self, path: &PrefabPath, file: &Json) -> Result<Vec<EntityId>> {
        let Some(files) = self.prefabs.files.clone() else {
            return Err(Error::new(
                ErrorCode::Unsupported,
                "this world has no file system to read prefabs from",
            ));
        };
        let mut updated = vec![PrefabTemplate::read_json(self, &*files, path, file)?];
        for variant in self
            .prefabs
            .templates
            .values()
            .filter(|template| template.bases.contains(path))
        {
            updated
                .push(PrefabTemplate::read_file(self, &*files, &variant.path).context("variant")?);
        }
        for new in &updated {
            if self
                .prefabs
                .find(&new.path)
                .is_some_and(|old| old.root().uuid != new.root().uuid)
            {
                let message = format!(
                    "prefab '{}': the root uuid changed, so live instances cannot be matched; keep the root uuid",
                    new.path.as_str()
                );
                return Err(Error::refused(message));
            }
            self.check_instances_can_hold(&new.path, &new.root().components)?;
        }
        let mut reparented = Vec::new();
        for new in updated {
            self.put_template(&Rc::new(new), &mut reparented)?;
        }
        Ok(reparented)
    }

    /// Goes on with the prefabs of `library`, in the live instances too. Returns whether any of them was different.
    pub fn take_prefabs(&mut self, library: PrefabLibrary) -> Result<bool> {
        let differs = |new: &&Rc<PrefabTemplate>| {
            (self.prefabs.find(&new.path)).is_some_and(|old| old.content_hash != new.content_hash)
        };
        let changed: Vec<_> = (library.templates.values().filter(differs))
            .cloned()
            .collect();
        for new in &changed {
            self.put_template(new, &mut Vec::new())?;
        }
        self.prefabs = library;
        Ok(!changed.is_empty())
    }

    fn put_template(
        &mut self,
        new: &Rc<PrefabTemplate>,
        reparented: &mut Vec<EntityId>,
    ) -> Result<()> {
        let path = new.path.as_str();
        let replaced = (self.prefabs.templates).insert(path.to_owned(), new.clone());
        let Some(old) = replaced else {
            return Ok(());
        };
        let instances = self
            .query::<(EntityId, &Prefab)>()
            .into_iter()
            .filter(|(_, marker)| marker.path == new.path);
        let roots: Vec<_> = instances
            .filter_map(|(root, _)| self.entities().uuid(root))
            .collect();
        for root in roots {
            self.reload_instance(&old, new, root, reparented)
                .context(format!("prefab '{path}': instance {root}"))?;
        }
        Ok(())
    }

    fn reload_instance(
        &mut self,
        old: &PrefabTemplate,
        new: &PrefabTemplate,
        root: Uuid,
        reparented: &mut Vec<EntityId>,
    ) -> Result<()> {
        let old_entities = old.instance_entities(self, root);
        let new_entities = new.instance_entities(self, root);
        for entity in &new_entities {
            let live = self.entities().find_by_uuid(entity.uuid);
            match (
                old_entities.iter().find(|old| old.uuid == entity.uuid),
                live,
            ) {
                (Some(old), Some(live)) => {
                    self.patch_part(live, entity.uuid == root, old, entity)?;
                }
                (None, None) => self.spawn_added_part(entity)?,
                // The scene removed it, or put back a part that was then saved to the prefab.
                (Some(_), None) | (None, Some(_)) => {}
            }
        }
        let is_dropped = |uuid: &Uuid| {
            !has(&new_entities, *uuid) && self.entities().find_by_uuid(*uuid).is_some()
        };
        let dropped: Vec<_> = old_entities
            .iter()
            .map(|entity| entity.uuid)
            .filter(is_dropped)
            .collect();
        self.reparent_scene_children(&old_entities, &dropped, reparented);
        for uuid in dropped {
            if let Some(live) = self.entities().find_by_uuid(uuid) {
                self.despawn(live);
            }
        }
        Ok(())
    }

    fn patch_part(
        &mut self,
        part: EntityId,
        is_root: bool,
        old: &InstanceEntity,
        new: &InstanceEntity,
    ) -> Result<()> {
        let (mut patch, mut removed) =
            find_component_changes(self, &old.components, &new.components);
        leave_out_removed_components(self, part, &old.components, &mut patch);
        if is_root {
            patch.remove("ChildOf");
            removed.retain(|component| component != "ChildOf");
            if removed.iter().any(|name| name == "Transform") {
                removed.retain(|name| name != "Transform");
                let defaults = Json::object();
                patch.set(
                    "Transform",
                    crate::links::find_changed_fields(
                        self,
                        "Transform",
                        &old.components["Transform"],
                        &defaults,
                    ),
                );
            }
            if let Some(transform) = patch.get_mut("Transform") {
                self.expect::<Prefab>(part)
                    .placement
                    .keep_inherited(transform);
                if transform.is_empty() && old.components.contains("Transform") {
                    patch.remove("Transform");
                }
            }
        }
        self.patch_components_json(part, &patch, FieldFilter::Saved)
            .map_err(invalid)?;
        self.remove_components_by_name(part, &removed)
            .map_err(invalid)?;
        if !is_root && new.name != old.name {
            self.insert(
                part,
                Name {
                    name: new.name.clone(),
                },
            );
        }
        Ok(())
    }

    fn spawn_added_part(&mut self, added: &InstanceEntity) -> Result<()> {
        let parent = parent_of_entry(&json_object! { "components": added.components.clone() });
        if parent.is_some_and(|parent| self.entities().find_by_uuid(parent).is_none()) {
            return Ok(());
        }
        let Some(spawned) = self.spawn_with_uuid(&added.name, added.uuid) else {
            let message = format!(
                "uuid {} for new entity '{}' is already used",
                added.uuid, added.name
            );
            return Err(Error::refused(message));
        };
        self.patch_components_json(spawned, &added.components, FieldFilter::Saved)
            .map_err(invalid)
    }

    /// What the scene itself put under parts that go away hangs under the nearest part that stays, at the same place.
    fn reparent_scene_children(
        &mut self,
        old: &[InstanceEntity],
        dropped: &[Uuid],
        reparented: &mut Vec<EntityId>,
    ) {
        let is_scene_child = |&(entity, child_of): &(EntityId, &ChildOf)| {
            let uuid = self.entities().expect_uuid(entity);
            let is_under_dropped = |parent: EntityRef| dropped.contains(&parent.id);
            child_of.parent.is_some_and(is_under_dropped) && !has(old, uuid)
        };
        let children: Vec<_> = self
            .query::<(EntityId, &ChildOf)>()
            .into_iter()
            .filter(is_scene_child)
            .map(|(child, _)| child)
            .collect();
        for child in children {
            let mut parent = self.expect::<ChildOf>(child).parent;
            let mut placed = self.get::<Transform>(child).cloned().unwrap_or_default();
            while let Some(link) = parent.filter(|parent| dropped.contains(&parent.id))
                && let Some(part) = self.entities().find_by_uuid(link.id)
            {
                if let Some(under) = self.get::<Transform>(part) {
                    placed.position = under.transform_point3(
                        placed
                            .position
                            .offset_from(WorldPosition::default())
                            .as_vec3(),
                    );
                    placed.rotation = (under.rotation * placed.rotation).normalize();
                    placed.scale = under.scale * placed.scale;
                }
                parent = self.get::<ChildOf>(part).and_then(|part_of| part_of.parent);
            }
            self.insert(child, ChildOf { parent });
            self.insert(child, placed);
            reparented.push(child);
        }
    }
}
