use super::{Prefab, PrefabEntity, PrefabTemplate};
use crate::components::{ChildOf, Transform};
use crate::entity::{EntityId, EntityRef};
use crate::links::{change_links, parse_link};
use crate::pool::{Component, Open};
use crate::world::World;
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;

/// An entity of the template as one instance has it.
#[derive(Clone, Debug, PartialEq)]
pub struct InstanceEntity {
    pub uuid: Uuid,
    pub name: String,
    pub components: Json,
}

impl PrefabTemplate {
    /// The UUID that an entity of the file has in the instance with this root.
    pub fn instance_uuid(&self, instance_root: Uuid, local: Uuid) -> Uuid {
        if local == self.root().uuid {
            return instance_root;
        }
        Uuid::from_name(&format!("prefab-instance:{instance_root}/{local}"))
    }

    /// The components that `entity` of the template has in the instance.
    pub fn instance_components(
        &self,
        source: &World,
        instance_root: Uuid,
        entity: &PrefabEntity,
    ) -> Json {
        let mut components = entity.components.clone();
        change_links(source, &mut components, |_, _, text| {
            let linked = self.instance_uuid(instance_root, parse_link(text)?);
            Some(linked.to_string())
        });
        components
    }

    /// One for each entity of the template, in the same order: the root first.
    pub fn instance_entities(&self, source: &World, instance_root: Uuid) -> Vec<InstanceEntity> {
        let instantiate = |entity: &PrefabEntity| InstanceEntity {
            uuid: self.instance_uuid(instance_root, entity.uuid),
            name: entity.name.clone(),
            components: self.instance_components(source, instance_root, entity),
        };
        self.entities.iter().map(instantiate).collect()
    }

    fn check_uuids_free(
        &self,
        world: &World,
        instance_root: Uuid,
        first_entity: usize,
    ) -> Result<()> {
        for entity in &self.entities[first_entity..] {
            let uuid = self.instance_uuid(instance_root, entity.uuid);
            if let Some(existing) = world.entities().find_by_uuid(uuid) {
                let message = format!(
                    "prefab '{}': uuid {uuid} for {} is already used by entity '{}' (was this instance root spawned \
                     twice?)",
                    self.path.as_str(),
                    entity.describe(),
                    world.name_of(existing)
                );
                return Err(Error::new(ErrorCode::Refused, message));
            }
        }
        Ok(())
    }
}

type RootSetter = Box<dyn FnOnce(&mut World, EntityId)>;

/// How to place a prefab: `SpawnOptions::at(position).with_root(Health { current: 5.0, ..Default::default() })`.
#[derive(Default)]
pub struct SpawnOptions {
    pub position: WorldPosition,
    /// `None` keeps the prefab root's own.
    pub rotation: Option<Quat>,
    pub scale: Option<Vec3>,
    pub name: String,
    pub parent: Option<EntityRef>,
    root_setters: Vec<RootSetter>,
}

impl SpawnOptions {
    pub fn at(position: WorldPosition) -> Self {
        Self {
            position,
            ..Self::default()
        }
    }
    /// Placed relative to the parent, which takes it along when it moves or despawns.
    pub fn under(parent: EntityRef) -> Self {
        Self {
            parent: Some(parent),
            ..Self::default()
        }
    }
    #[must_use]
    pub fn with_rotation(mut self, rotation: Quat) -> Self {
        self.rotation = Some(rotation);
        self
    }
    #[must_use]
    pub fn with_scale(mut self, scale: Vec3) -> Self {
        self.scale = Some(scale);
        self
    }
    #[must_use]
    pub fn with_name(mut self, name: impl Into<String>) -> Self {
        self.name = name.into();
        self
    }
    #[must_use]
    pub fn with_root<T: Component<Key = Open>>(mut self, component: T) -> Self {
        self.root_setters
            .push(Box::new(|world, root| world.insert(root, component)));
        self
    }
    /// Changes a component of the root, which gets it when it has none.
    #[must_use]
    pub fn edit_root<T: Component<Key = Open>>(
        mut self,
        change: impl for<'a> FnOnce(T::Write<'a>) + 'static,
    ) -> Self {
        self.root_setters
            .push(Box::new(|world, root| change(world.get_or_add::<T>(root))));
        self
    }
}

pub struct PendingSpawn {
    pub prefab: PrefabPath,
    pub root: Uuid,
    pub options: SpawnOptions,
}

pub fn is_instance_root_component(component: &str) -> bool {
    matches!(component, "Transform" | "ChildOf" | "Prefab")
}

/// The scene places an instance's root, not the prefab.
pub(crate) fn erase_placement(transform: &mut Json) {
    ["position", "rotation", "scale"]
        .iter()
        .for_each(|key| transform.remove(key));
}

pub(crate) fn take_scene_references(components: &mut Json) -> Json {
    let mut references = Json::object();
    components.members_mut().retain(|component, fields| {
        let stays = is_instance_root_component(component);
        if !stays {
            references.set(component, std::mem::take(fields));
        }
        stays
    });
    references
}

fn invalid(error: Error, context: &str) -> Error {
    Error::invalid(format!("{context}: {error}"))
}

impl World {
    pub(super) fn create_instance_entity(
        &mut self,
        entity: &InstanceEntity,
        name: &str,
    ) -> Result<EntityId> {
        let Some(created) = self.spawn_with_uuid(name, entity.uuid) else {
            let message = format!("could not create entity '{}'", entity.name);
            return Err(Error::new(ErrorCode::Internal, message));
        };
        self.patch_components_json(created, &entity.components, FieldFilter::Saved)
            .map_err(|error| {
                self.despawn(created);
                invalid(
                    error,
                    &format!("entity '{}' ({})", entity.name, entity.uuid),
                )
            })?;
        Ok(created)
    }

    /// Makes all of the entities, or none.
    fn create_instance_entities(
        &mut self,
        entities: &[InstanceEntity],
        root_name: Option<&str>,
    ) -> Result<Vec<EntityId>> {
        let mut created = Vec::with_capacity(entities.len());
        for entity in entities {
            let name = root_name
                .filter(|_| created.is_empty())
                .unwrap_or(&entity.name);
            match self.create_instance_entity(entity, name) {
                Ok(entity) => created.push(entity),
                Err(error) => {
                    self.despawn_in_reverse(&created);
                    return Err(error);
                }
            }
        }
        Ok(created)
    }
    fn despawn_in_reverse(&mut self, created: &[EntityId]) {
        created
            .iter()
            .rev()
            .for_each(|&entity| self.despawn(entity));
    }

    pub fn spawn_prefab_now(&mut self, spawn: PendingSpawn) -> Result<()> {
        let template = self.load_prefab(&spawn.prefab)?;
        let path = template.path.as_str();
        let PendingSpawn {
            root: root_uuid,
            options,
            ..
        } = spawn;
        template.check_uuids_free(self, root_uuid, 0)?;
        if let Some(EntityRef { id: parent, .. }) = options.parent {
            self.check_parent_of_new(parent, template.height)
                .map_err(|error| invalid(error, &format!("prefab '{path}': parent {parent}")))?;
        }

        let entities = template.instance_entities(self, root_uuid);
        let root_name = Some(&*options.name).filter(|name| !name.is_empty());
        let created = self
            .create_instance_entities(&entities, root_name)
            .context(format!("prefab '{path}'"))?;
        self.set_up_root(created[0], &spawn.prefab, options)
            .map_err(|error| {
                self.despawn_in_reverse(&created);
                invalid(error, &format!("prefab '{path}'"))
            })
    }

    fn set_up_root(
        &mut self,
        root: EntityId,
        prefab: &PrefabPath,
        options: SpawnOptions,
    ) -> Result<()> {
        self.get_or_add::<Transform>(root).edit(|transform| {
            transform.position = options.position;
            transform.rotation = options.rotation.unwrap_or(transform.rotation);
            transform.scale = options.scale.unwrap_or(transform.scale);
        });
        self.insert(
            root,
            Prefab {
                path: prefab.clone(),
            },
        );
        for setter in options.root_setters {
            setter(self, root);
        }
        self.check_rules_after(Some(root), &Json::Null, &[])
            .context("root")?;
        if options.parent.is_some() {
            if let Some(root_only) = self.find_root_only(root) {
                bail!(
                    "its root holds {root_only}, which only a root of the world may have, so it cannot get a parent"
                );
            }
            self.insert(
                root,
                ChildOf {
                    parent: options.parent,
                },
            );
        }
        Ok(())
    }

    fn refuse_as_parented(&self, root: EntityId, prefab: &PrefabPath, root_only: &str) -> Error {
        let message = format!(
            "{root_only} only works on an entity without a parent, and instance '{}' ({}) of prefab '{}' has one",
            self.name_of(root),
            self.entities().expect_uuid(root),
            prefab.as_str()
        );
        Error::new(ErrorCode::Refused, message)
    }

    /// Refuses root components that a live instance of the prefab cannot take because it has a parent.
    pub fn check_instances_can_hold(
        &self,
        prefab: &PrefabPath,
        root_components: &Json,
    ) -> Result<()> {
        let Some(root_only) = self.find_root_only_in(root_components) else {
            return Ok(());
        };
        let mut instances = self.query::<(EntityId, &Prefab, &ChildOf)>().into_iter();
        let parented = instances
            .find(|(_, marker, child_of)| marker.path == *prefab && child_of.parent.is_some());
        parented.map_or(Ok(()), |(root, ..)| {
            Err(self.refuse_as_parented(root, prefab, root_only))
        })
    }

    /// Gives the root of an instance in a scene what its prefab holds.
    pub(crate) fn expand_prefab_instance(
        &mut self,
        root: EntityId,
        scene_references: &Json,
    ) -> Result<()> {
        let Some(marker) = self.get::<Prefab>(root) else {
            bail!("entity has no Prefab component")
        };
        let path = marker.path.clone();
        let root_uuid = self.entities().expect_uuid(root);
        let template = self.load_prefab(&path)?;
        template.check_uuids_free(self, root_uuid, 1)?;
        if let Some(root_only) = self.find_root_only_in(&template.root().components)
            && self
                .get::<ChildOf>(root)
                .is_some_and(|child_of| child_of.parent.is_some())
        {
            return Err(self.refuse_as_parented(root, &path, root_only));
        }
        let mut entities = template.instance_entities(self, root_uuid);
        let root_components = &mut entities[0].components;
        root_components.remove("ChildOf");
        if let Some(transform) = root_components.get_mut("Transform") {
            erase_placement(transform);
        }
        let context = format!("prefab '{}'", path.as_str());
        self.patch_components_json(root, &entities[0].components, FieldFilter::Saved)
            .map_err(|error| invalid(error, &format!("{context}: root")))?;
        self.patch_components_json(root, scene_references, FieldFilter::Saved)
            .map_err(|error| invalid(error, &format!("{context}: scene references")))?;
        self.create_instance_entities(&entities[1..], None)
            .context(context)?;
        Ok(())
    }

    /// The UUIDs of what an instance's prefab put under its root.
    pub fn prefab_instance_members(&self, root: EntityId) -> Vec<Uuid> {
        let template = self
            .get::<Prefab>(root)
            .and_then(|marker| self.prefabs.find(&marker.path));
        let (Some(template), Some(root)) = (template, self.entities().uuid(root)) else {
            return Vec::new();
        };
        template.entities[1..]
            .iter()
            .map(|entity| template.instance_uuid(root, entity.uuid))
            .collect()
    }
}
