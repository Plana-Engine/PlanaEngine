use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::uuid::Uuid;
use plana_world::components::{ChildOf, GlobalTransform, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::check_part_stays_in_instance;
use plana_world::world::World;

use super::{WorldEditor, field_names, refused};

/// What someone asks to change of one entity.
#[derive(Clone, Debug, Default)]
pub struct EntityChanges {
    pub name: Option<String>,
    pub components: Json,
    pub remove_components: Vec<String>,
    pub look_at: Option<WorldPosition>,
    pub place: PlaceUnderNewParent,
}

/// What becomes of the place when the parent changes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum PlaceUnderNewParent {
    /// The entity moves: its Transform is relative to the new parent.
    #[default]
    KeepLocal,
    /// The entity stays where it is in the world.
    KeepWorld,
}

impl EntityChanges {
    pub fn is_empty(&self) -> bool {
        self.name.is_none()
            && self.components.is_empty()
            && self.remove_components.is_empty()
            && self.look_at.is_none()
    }
    pub fn moves_entity(&self) -> bool {
        let sets = |component| self.components.contains(component);
        self.look_at.is_some()
            || sets("Transform")
            || sets("Mesh")
            || sets("ChildOf")
            || self.loses_parent()
    }
    fn loses_parent(&self) -> bool {
        self.remove_components.iter().any(|name| name == "ChildOf")
    }
}

/// The parent that `components` name, when they name one.
fn parent_in(components: &Json) -> Option<Uuid> {
    let parent = components.get("ChildOf").get("Parent").as_str()?;
    Uuid::parse(parent).filter(|uuid| uuid.is_valid())
}

pub(super) fn sets_no_parent(components: &Json) -> bool {
    let parent = components.get("ChildOf").find("Parent");
    parent.is_none_or(|parent| parent.as_str().is_some_and(str::is_empty))
        || (parent.is_some_and(Json::is_string) && parent_in(components).is_none())
}

/// The parent the entity has once the components are applied.
fn parent_after(world: &World, entity: Option<EntityId>, components: &Json) -> Option<Uuid> {
    if components.get("ChildOf").contains("Parent") {
        return parent_in(components);
    }
    let parent = world.get::<ChildOf>(entity?)?.parent.id;
    parent.is_valid().then_some(parent)
}

fn check_editable(world: &World, changes: &EntityChanges) -> Result<()> {
    let changed = changes
        .components
        .members()
        .keys()
        .chain(&changes.remove_components);
    for component in changed {
        let pool = world.pool_by_name(component);
        if pool.is_some_and(|pool| pool.info().fixed_at_spawn) {
            return Err(refused(format!(
                "{component} is set when the entity is made and stays: spawn another entity instead (a prefab with \
                 prefab_spawn)"
            )));
        }
    }
    Ok(())
}

fn check_parenting(world: &World, entity: Option<EntityId>, changes: &EntityChanges) -> Result<()> {
    let components = &changes.components;
    let Some(parent) = parent_after(world, entity, components) else {
        return Ok(());
    };
    if changes.look_at.is_some() {
        bail!(
            "LookAt cannot aim an entity with a ChildOf parent (its rotation is relative to the parent); set \
             Transform.Rotation in the parent's space instead"
        );
    }
    let present = entity.and_then(|entity| world.find_root_only(entity));
    if let Some(root_only) = present.or_else(|| world.find_root_only_in(components)) {
        bail!(
            "ChildOf is not allowed with the {root_only} component: it only works on an entity without a parent"
        );
    }
    match entity {
        Some(entity) => world.check_parent(entity, parent),
        None => world.check_parent_of_new(parent, 0),
    }
}

/// What the game spawned goes with Stop and is in no scene file, so an entity of the scene would be left with a place
/// relative to nothing.
fn check_parent_lasts(
    world: &World,
    entity: Option<EntityId>,
    changes: &EntityChanges,
) -> Result<()> {
    let is_of_game = |entity| world.is_spawned_at_runtime(entity);
    if entity.is_some_and(is_of_game) {
        return Ok(());
    }
    let parent = parent_in(&changes.components);
    let parent = parent.and_then(|parent| world.entities().find_by_uuid(parent));
    if parent.is_some_and(is_of_game) {
        return Err(refused(
            "the game made that parent, so it goes away with Stop; pick a parent that is in the scene",
        ));
    }
    Ok(())
}

/// The changes with the Transform that keeps the entity in its place under the parent they give it.
fn with_kept_place(
    world: &World,
    entity: EntityId,
    mut changes: EntityChanges,
) -> Result<EntityChanges> {
    let loses_parent = changes.loses_parent();
    let gets_parent = changes.components.contains("ChildOf");
    let Some(place) = world.get::<GlobalTransform>(entity) else {
        return Ok(changes);
    };
    if !loses_parent && !gets_parent {
        return Ok(changes);
    }
    if changes.components.contains("Transform") {
        bail!("KeepWorldTransform writes Transform itself; give only one of them");
    }
    let parent = if loses_parent {
        None
    } else {
        parent_after(world, Some(entity), &changes.components)
    };
    let parent = parent.and_then(|parent| world.entities().find_by_uuid(parent));
    let mut local = Transform {
        position: place.position,
        rotation: place.rotation,
        scale: place.scale,
        ..Transform::default()
    };
    if let Some(parent) = parent.and_then(|parent| world.get::<GlobalTransform>(parent)) {
        if parent.scale.to_array().contains(&0.0) {
            return Err(refused(
                "the new parent has a zero scale, so no place can be kept",
            ));
        }
        let to_parent = parent.rotation.inverse();
        let offset = to_parent.as_dquat() * place.position.offset_from(parent.position);
        local.position = WorldPosition::default() + offset / parent.scale.as_dvec3();
        local.rotation = (to_parent * place.rotation).normalize();
        local.scale = place.scale / parent.scale;
    }
    let transform = json_object! {
        "Position": local.position.to_json(FieldFilter::Editable),
        "Rotation": local.rotation.to_json(FieldFilter::Editable),
        "Scale": local.scale.to_json(FieldFilter::Editable),
    };
    if changes.components.is_null() {
        changes.components = Json::object();
    }
    changes.components.set("Transform", transform);
    Ok(changes)
}

/// Null in a list of numbers keeps the number that is there.
fn keeps_numbers(asked: &Json) -> bool {
    asked.elements().iter().any(Json::is_null)
}

fn fill_kept_numbers(asked: &Json, now: &Json) -> Json {
    let mut filled = asked.clone();
    if asked.elements().len() == now.elements().len() {
        for (index, number) in now.elements().iter().enumerate() {
            if asked.at(index).is_null() && number.is_number() {
                *filled.at_mut(index) = number.clone();
            }
        }
    }
    filled
}

fn read_field(world: &World, entity: EntityId, component: &str, field: &str) -> Json {
    let pool = world.pool_by_name(component);
    let values = pool.and_then(|pool| pool.read_json(entity, FieldFilter::Saved));
    values.map_or(Json::Null, |values| values.get(field).clone())
}

/// The fields of the components whose list of numbers is given only in part.
fn list_partial_fields(components: &Json) -> Vec<(&str, &str, &Json)> {
    let mut partial = Vec::new();
    for (component, fields) in components.members() {
        for (field, value) in fields.members() {
            if keeps_numbers(value) {
                partial.push((&**component, &**field, value));
            }
        }
    }
    partial
}

impl WorldEditor<'_> {
    pub fn change(&mut self, entity: EntityId, asked: &EntityChanges) -> Result<()> {
        let whole = match asked.place {
            PlaceUnderNewParent::KeepLocal => asked.clone(),
            PlaceUnderNewParent::KeepWorld => with_kept_place(self.world(), entity, asked.clone())?,
        };
        let mut changes = whole.clone();
        for (component, field, value) in list_partial_fields(&whole.components) {
            let now = read_field(self.world(), entity, component, field);
            let filled = fill_kept_numbers(value, &now);
            changes.components.entry(component).set(field, filled);
        }
        if let Some(name) = changes.name.take() {
            let name = name.trim();
            if name.is_empty() {
                bail!("an entity's name cannot be blank");
            }
            if self.world().name_of(entity) != name {
                changes.name = Some(name.to_owned());
            }
        }
        if changes.is_empty() {
            return Ok(());
        }
        self.check_not_dragged(entity)?;
        self.check_changes(Some(entity), &changes)?;
        let edited = self.read_edited_numbers(entity, &whole.components)?;
        if let Some(name) = &changes.name {
            self.rename(entity, name);
        }
        self.record_before(entity, &changes);
        self.apply_fields(entity, &changes.components)?;
        if !edited.is_empty() {
            let (world, edits) = self.runtime.world_and_edits();
            let uuid = world.entities().uuid(entity).unwrap_or_default();
            edits.replace_recorded_fields(uuid, &edited);
        }
        if !changes.remove_components.is_empty() {
            let (world, edits) = self.runtime.world_and_edits();
            world.remove_components_by_name(entity, &changes.remove_components)?;
            for component in &changes.remove_components {
                edits.record_component_removed(world, entity, component);
            }
            world.sync_transforms();
        }
        if let Some(target) = changes.look_at {
            let place = self.world().get::<Transform>(entity);
            let mut turned = place.cloned().unwrap_or_default();
            turned.look_at(target, Vec3::Y);
            let rotation = turned.rotation.to_json(FieldFilter::Editable);
            let components = json_object! { "Transform": json_object! { "Rotation": rotation } };
            self.apply_fields(entity, &components)?;
        }
        Ok(())
    }

    fn record_before(&mut self, entity: EntityId, changes: &EntityChanges) {
        let step = self.undo.open_step(self.source, self.runtime);
        for (component, fields) in changes.components.members() {
            step.record_fields(self.runtime, entity, component, &field_names(fields));
        }
        for component in &changes.remove_components {
            step.record_component_removed(self.runtime, entity, component);
        }
        if changes.look_at.is_some() {
            step.record_fields(self.runtime, entity, "Transform", &["Rotation"]);
        }
    }

    pub(super) fn apply_fields(&mut self, entity: EntityId, components: &Json) -> Result<()> {
        if components.is_empty() {
            return Ok(());
        }
        self.runtime
            .edit_components(entity, components, FieldFilter::Editable)?;
        let (world, edits) = self.runtime.world_and_edits();
        for (component, fields) in components.members() {
            edits.record_fields(world, entity, component, &field_names(fields));
        }
        Ok(())
    }

    /// While playing, the lists of numbers that are changed only in part, with the rest as a save would write it and
    /// not as the game moved it.
    fn read_edited_numbers(&self, entity: EntityId, components: &Json) -> Result<Json> {
        let mut edited = Json::object();
        if !self.runtime.has_play_started() {
            return Ok(edited);
        }
        for (component, field, value) in list_partial_fields(components) {
            let before = self.read_edited_field(entity, component, field)?;
            let filled = fill_kept_numbers(value, &before);
            if !keeps_numbers(&filled) {
                edited.entry_object(component).set(field, filled);
            }
        }
        Ok(edited)
    }

    /// What a save would write now.
    fn read_edited_field(&self, entity: EntityId, component: &str, field: &str) -> Result<Json> {
        let uuid = self.world().entities().uuid(entity).unwrap_or_default();
        if let Some(edits) = self.scene_edits().find(uuid) {
            let fields = if edits.is_spawned() {
                edits.spawned_entry.get("Components").find(component)
            } else {
                edits.changed_fields.get(component)
            };
            if let Some(value) = fields.and_then(|fields| fields.find(field)) {
                return Ok(value.clone());
            }
        }
        let saved = self.runtime.read_saved_scene()?;
        let in_file = saved.entities().find_by_uuid(uuid);
        Ok(in_file.map_or(Json::Null, |entity| {
            read_field(&saved, entity, component, field)
        }))
    }

    pub(super) fn check_changes(
        &self,
        entity: Option<EntityId>,
        changes: &EntityChanges,
    ) -> Result<()> {
        let world = self.world();
        let components = &changes.components;
        check_editable(world, changes)?;
        if !components.is_null() {
            world.check_components_json(entity, components, FieldFilter::Editable)?;
        }
        if changes.look_at.is_some() && components.get("Transform").contains("Rotation") {
            bail!(
                "LookAt and Transform.Rotation both set the entity's rotation; give only one of them"
            );
        }
        world.check_components_removable(&changes.remove_components)?;
        self.check_stays_in_open_prefab(entity, changes)?;
        if let Some(entity) = entity {
            check_part_stays_in_instance(world, entity, components, &changes.remove_components)?;
        }
        check_parenting(world, entity, changes)?;
        // What an instance's root gets, the prefab file gets, and with it every other instance.
        if let Some(instance) = entity.and_then(|entity| world.get::<Prefab>(entity)) {
            world.check_instances_can_hold(&instance.path, components)?;
        }
        check_parent_lasts(world, entity, changes)?;
        world
            .check_rules_after(entity, components, &changes.remove_components)
            .map_err(|error| Error::new(ErrorCode::Refused, error.message))
    }

    /// Everything a person puts into an open prefab hangs under its root; what the preview stage holds is no part of
    /// it.
    fn check_stays_in_open_prefab(
        &self,
        entity: Option<EntityId>,
        changes: &EntityChanges,
    ) -> Result<()> {
        let world = self.world();
        let Some(root) = self.runtime.find_open_prefab_root() else {
            return Ok(());
        };
        if entity.is_some_and(|entity| world.is_spawned_at_runtime(entity)) {
            return Ok(());
        }
        let sets_parent = changes.components.contains("ChildOf");
        if entity == Some(root) {
            if sets_parent {
                return self.check_not_open_prefab_root(root, "put under a parent");
            }
            if changes.look_at.is_some() || changes.components.contains("Transform") {
                return Err(refused(
                    "the root's Transform is not part of a prefab: each placed instance has its own; move, turn or \
                     scale the parts under the root instead",
                ));
            }
            return Ok(());
        }
        if changes.loses_parent() || (sets_parent && sets_no_parent(&changes.components)) {
            let root = world.entities().uuid(root).unwrap_or_default();
            return Err(refused(format!(
                "a part of the open prefab needs a ChildOf parent inside it (its root is {root})"
            )));
        }
        let parent = parent_in(&changes.components);
        let parent = parent.and_then(|parent| world.entities().find_by_uuid(parent));
        if parent.is_some_and(|parent| world.is_spawned_at_runtime(parent)) {
            return Err(refused(
                "that parent belongs to the preview stage, which is never saved; pick a parent inside the open prefab",
            ));
        }
        Ok(())
    }
}
