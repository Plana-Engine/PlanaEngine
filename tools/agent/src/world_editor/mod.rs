//! The only way an edit command changes the world. Every call checks the change, refuses what the person holds, and
//! records the change for undo and for the next save of the scene.

mod changes;
mod discard;
mod placement;
mod prefabs;

use plana_asset::builtin_primitives::{
    CAPSULE_MESH_PATH, CONE_MESH_PATH, CYLINDER_MESH_PATH, PLANE_MESH_PATH, RAMP_MESH_PATH,
    SPHERE_MESH_PATH,
};
use plana_core::bail;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_runtime::runtime::Runtime;
use plana_world::components::{ChildOf, Name, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::{
    EntityCopies, check_parts_can_go, duplicate_entities, is_instance_part, paste_entities,
    record_despawned_with,
};
use plana_world::prefab::{PendingSpawn, Prefab, SpawnOptions};
use plana_world::scene::edits::SceneEditSet;
use plana_world::world::World;

pub use changes::{EntityChanges, PlaceUnderNewParent};

use crate::EditSource;
use crate::undo::{UndoStack, UndoStep};

pub struct WorldEditor<'a> {
    runtime: &'a mut Runtime,
    undo: &'a mut UndoStack,
    source: &'a EditSource,
}

fn field_names(fields: &Json) -> Vec<&str> {
    fields.members().keys().map(|field| &**field).collect()
}

fn look_at(world: &mut World, entity: EntityId, target: WorldPosition) {
    let mut place = world.get_or_add::<Transform>(entity);
    place.edit(|place| place.look_at(target, Vec3::Y));
}

/// The Collider fields that differ from the defaults, which fit the box.
fn make_primitive_collider(mesh_path: &str) -> Json {
    match mesh_path {
        SPHERE_MESH_PATH => json_object! { "shape": "Sphere" },
        CAPSULE_MESH_PATH => json_object! { "shape": "Capsule" },
        // The plane has no thickness: a thin box whose top is the plane.
        PLANE_MESH_PATH => json_object! {
            "half_extents_m": vec![0.5, 0.05, 0.5],
            "local_offset_m": vec![0.0, -0.05, 0.0],
        },
        CONE_MESH_PATH | CYLINDER_MESH_PATH | RAMP_MESH_PATH => {
            json_object! { "shape": "Mesh", "mesh_asset_path": mesh_path }
        }
        _ => Json::object(),
    }
}

/// What the primitive needs, with the fields that `components` give instead; a component that is null is left out.
fn with_primitive(mesh_path: &str, components: Json) -> Json {
    let mut whole = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": mesh_path },
    };
    // A Collider works only on an entity without a parent.
    if changes::sets_no_parent(&components) {
        whole.set("Collider", make_primitive_collider(mesh_path));
    }
    for (component, fields) in components.members() {
        if fields.is_null() {
            whole.remove(component);
        } else if !fields.is_object() {
            whole.set(component, fields.clone());
        } else {
            let target = whole.entry_object(component);
            for (field, value) in fields.members() {
                target.set(field, value.clone());
            }
        }
    }
    whole
}

impl<'a> WorldEditor<'a> {
    pub(crate) fn new(
        runtime: &'a mut Runtime,
        undo: &'a mut UndoStack,
        source: &'a EditSource,
    ) -> Self {
        Self {
            runtime,
            undo,
            source,
        }
    }

    pub fn runtime(&self) -> &Runtime {
        self.runtime
    }
    pub fn world(&self) -> &World {
        &self.runtime.world
    }
    pub fn scene_edits(&self) -> &SceneEditSet {
        self.runtime.scene_edits()
    }

    fn open_step(&mut self) -> &mut UndoStep {
        self.undo.open_step(self.source, self.runtime)
    }

    fn check_no_effect_open(&self) -> Result<()> {
        if self.runtime.find_open_effect().is_none() {
            return Ok(());
        }
        Err(Error::refused(
            "a particle effect is open, and its file holds emitters, not entities (particle_patch); load a scene to \
             place entities",
        ))
    }

    fn check_not_dragged(&self, entity: EntityId) -> Result<()> {
        let uuid = self.world().entities().expect_uuid(entity);
        let uuid = uuid.to_string();
        let shown = format!("entity '{}' ({uuid})", self.world().name_of(entity));
        self.check_not_held(&uuid, &shown)
    }

    fn check_not_held(&self, edited: &str, shown: &str) -> Result<()> {
        if !self.undo.is_held_by_other(edited, self.source) {
            return Ok(());
        }
        Err(Error::refused(format!(
            "the person is dragging a value of {shown} in the Editor right now, so nothing changed; try again when \
             they let go"
        )))
    }

    fn check_not_open_prefab_root(&self, entity: EntityId, verb: &str) -> Result<()> {
        if self.runtime.find_open_prefab_root() != Some(entity) {
            return Ok(());
        }
        Err(Error::refused(format!(
            "the root of the open prefab cannot be {verb}: a prefab has exactly one root"
        )))
    }

    fn record_spawned(&mut self, entity: EntityId) {
        let step = self.undo.open_step(self.source, self.runtime);
        let world = &self.runtime.world;
        let uuid = world.entities().expect_uuid(entity);
        step.record_spawned(self.runtime, uuid, world.is_spawned_at_runtime(entity));
        if !is_instance_part(world, entity) {
            let (world, edits) = self.runtime.world_and_edits();
            edits.record_spawn(world, entity, None);
        }
    }

    fn record_despawned(&mut self, removed: &[EntityId]) {
        let step = self.undo.open_step(self.source, self.runtime);
        for &entity in removed {
            step.record_despawned(self.runtime, entity);
            let (world, edits) = self.runtime.world_and_edits();
            record_despawned_with(edits, world, entity, removed);
        }
    }

    pub fn spawn(
        &mut self,
        uuid: Uuid,
        name: &str,
        primitive: Option<&str>,
        components: &Json,
        look_at_point: Option<WorldPosition>,
    ) -> Result<EntityId> {
        self.check_no_effect_open()?;
        let mut components = match components {
            Json::Null => Json::object(),
            Json::Object(_) => components.clone(),
            _ => bail!("'components' must be a JSON object"),
        };
        if let Some(root) = self.runtime.find_open_prefab_root()
            && changes::sets_no_parent(&components)
        {
            let root = self.world().entities().expect_uuid(root);
            components.set("ChildOf", json_object! { "parent": root.to_string() });
        }
        if let Some(mesh_path) = primitive {
            components = with_primitive(mesh_path, components);
        }
        self.check_changes(
            None,
            &EntityChanges {
                components: components.clone(),
                look_at: look_at_point,
                ..EntityChanges::default()
            },
        )?;
        let world = &mut self.runtime.world;
        let created = world.spawn_with_uuid(name, uuid).ok_or_else(|| {
            Error::refused(format!(
                "an entity with uuid {uuid} already exists; use entity_patch to change it"
            ))
        })?;
        if let Err(error) = world.patch_components_json(created, &components, FieldFilter::Editable)
        {
            world.despawn(created);
            return Err(error);
        }
        if let Some(target) = look_at_point {
            look_at(world, created, target);
        }
        world.sync_transforms();
        self.record_spawned(created);
        Ok(created)
    }

    pub fn spawn_prefab(
        &mut self,
        spawn: PendingSpawn,
        look_at_point: Option<WorldPosition>,
    ) -> Result<EntityId> {
        self.check_no_effect_open()?;
        if self.runtime.find_open_prefab_root().is_some() {
            return Err(Error::refused(
                "a prefab cannot hold another prefab, and a prefab is open; add its parts with entity_spawn, or load \
                 a scene to place instances",
            ));
        }
        if look_at_point.is_some() && spawn.options.parent.is_some() {
            return Err(Error::invalid(
                "look_at cannot be combined with Parent: the root's rotation is relative to its parent",
            ));
        }
        let prefab = spawn.prefab.as_str();
        if !self.runtime.files().exists(prefab) {
            return Err(Error::not_found(format!(
                "prefab '{prefab}' has no file, so a scene with it could not load it again"
            )));
        }
        let root = spawn.root;
        let world = &mut self.runtime.world;
        world.spawn_prefab_now(spawn)?;
        let root = find_entity(world, root)?;
        if let Some(target) = look_at_point {
            look_at(world, root, target);
            world
                .get_mut::<Prefab>(root)
                .expect("spawned prefab")
                .placement
                .rotation = true;
        }
        world.sync_transforms();
        self.record_spawned(root);
        Ok(root)
    }

    pub fn duplicate(&mut self, roots: &[EntityId]) -> Result<EntityCopies> {
        self.check_no_effect_open()?;
        for &root in roots {
            self.check_not_open_prefab_root(root, "duplicated")?;
        }
        let copies = duplicate_entities(&mut self.runtime.world, roots)?;
        self.record_copies(&copies);
        Ok(copies)
    }

    /// Takes what `copy_entities` gave; in an open prefab the copies hang under its root.
    pub fn paste(&mut self, copied: &Json) -> Result<EntityCopies> {
        self.check_no_effect_open()?;
        let parent_of_orphans = self.runtime.find_open_prefab_root();
        let copies = paste_entities(&mut self.runtime.world, copied, parent_of_orphans)?;
        self.record_copies(&copies);
        Ok(copies)
    }

    fn record_copies(&mut self, copies: &EntityCopies) {
        for &copy in &copies.all {
            self.record_spawned(copy);
        }
    }

    /// Returns everything that went.
    pub fn despawn(&mut self, root: EntityId) -> Result<Vec<Uuid>> {
        self.check_not_open_prefab_root(root, "removed")?;
        let members = self.world().with_descendants(&[root]);
        for &member in &members {
            self.check_not_dragged(member)?;
        }
        check_parts_can_go(self.world(), &members)?;
        self.record_despawned(&members);
        let entities = self.world().entities();
        let uuids = members.iter().filter_map(|&member| entities.uuid(member));
        let removed = uuids.collect();
        self.runtime.world.despawn(root);
        Ok(removed)
    }

    pub fn rename(&mut self, entity: EntityId, name: &str) {
        self.undo
            .open_step(self.source, self.runtime)
            .record_name(self.runtime, entity);
        let name = name.to_owned();
        self.runtime.world.insert(entity, Name { name });
        let (world, edits) = self.runtime.world_and_edits();
        edits.record_name(world, entity);
    }

    fn read_tuning_fields(&self, name: &str) -> Json {
        let world = self.world();
        let mut fields = world.tuning_to_json(name, FieldFilter::Editable);
        if let (Some(slot), Json::Object(_)) = (world.find_tuning(name), &fields) {
            fields
                .members_mut()
                .retain(|field, _| !slot.is_view_option(field));
        }
        fields
    }

    pub fn patch_tuning(&mut self, name: &str, patch: &Json) -> Result<()> {
        self.change_tuning(name, |runtime| runtime.patch_tuning(name, patch))
    }
    /// Every field goes back to its value in the tuning file.
    pub fn reset_tuning(&mut self, name: &str) -> Result<()> {
        let slot = self.world().find_tuning(name);
        let saved = slot.map_or_else(Json::object, |slot| slot.saved.clone());
        self.change_tuning(name, |runtime| runtime.restore_tuning_fields(name, &saved))
    }
    fn change_tuning(
        &mut self,
        name: &str,
        change: impl FnOnce(&mut Runtime) -> Result<()>,
    ) -> Result<()> {
        self.check_not_held(name, &format!("tuning '{name}'"))?;
        let before = self.read_tuning_fields(name);
        change(self.runtime)?;
        let now = self.read_tuning_fields(name);
        if now != before {
            self.open_step().record_tuning_change(name, &before, &now);
        }
        Ok(())
    }
    pub fn change_material_look(&mut self, path: &str, fields: &Json) -> Result<()> {
        self.check_not_held(path, &format!("material '{path}'"))?;
        let before = self.runtime.material_look(path)?;
        self.runtime.change_material_look(path, fields)?;
        let now = self.runtime.material_look(path)?;
        if now != before {
            self.open_step().record_look_change(path, &before, &now);
        }
        Ok(())
    }

    /// All of them without a path. Returns how many were changed before.
    pub fn reset_material_looks(&mut self, path: Option<&str>) -> usize {
        let changed = self.runtime.changed_material_looks();
        let picked = changed
            .iter()
            .filter(|(changed, _)| path.is_none_or(|path| path == *changed));
        let mut count = 0;
        for (path, before) in picked {
            self.runtime.reset_material_look(path);
            let now = self.runtime.material_look(path).unwrap_or_default();
            self.open_step().record_look_change(path, before, &now);
            count += 1;
        }
        count
    }

    /// Changes the effect at the path through one of `Runtime`'s calls, such as `patch_effect`.
    pub fn edit_particle_effect(
        &mut self,
        path: &str,
        edit: impl FnOnce(&mut Runtime) -> Result<()>,
    ) -> Result<()> {
        self.check_not_held(path, &format!("effect '{path}'"))?;
        let before = self.runtime.read_effect(path)?.root;
        edit(self.runtime)?;
        let now = self.runtime.read_effect(path)?.root;
        if now != before {
            self.open_step().record_effect_change(path, before, now);
        }
        Ok(())
    }
}

fn find_entity(world: &World, uuid: Uuid) -> Result<EntityId> {
    let entities = world.entities();
    let gone = || {
        Error::not_found(if entities.is_parked(uuid) {
            format!(
                "the entity {uuid} is parked, because no player or camera is near it: stop the game or go there to \
                 edit it"
            )
        } else {
            format!("no entity has the uuid {uuid}")
        })
    };
    entities.find_by_uuid(uuid).ok_or_else(gone)
}

/// The place, name and parent that an instance takes over from the entity it replaces.
fn options_like(world: &World, entity: EntityId) -> SpawnOptions {
    let place = world.get::<Transform>(entity);
    let child_of = world.get::<ChildOf>(entity);
    let mut options = SpawnOptions::default().with_name(world.name_of(entity));
    options.parent = child_of.and_then(|child_of| child_of.parent);
    if let Some(place) = place {
        options.position = place.position;
    }
    options
}
