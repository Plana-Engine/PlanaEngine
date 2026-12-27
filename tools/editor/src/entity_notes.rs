//! Why an entity does not look as its values say, which Details tells.

use plana_anim::components::SkinnedMesh;
use plana_asset::builtin_primitives::is_builtin_asset_path;
use plana_core::reflect::{FieldFilter, FieldKind};
use plana_physics::components::Collider;
use plana_physics::layers::PhysicsLayersParams;
use plana_platform::files::Files as _;
use plana_world::components::{Camera, DirectionalLight, Environment, Mesh, Projection, SpotLight};
use plana_world::entity::EntityId;
use plana_world::world_systems::choose_active_camera;

use crate::context::EditorContext;
use crate::names::entity_label;

pub(crate) fn list_entity_notes(cx: &EditorContext, entity: EntityId) -> Vec<String> {
    let mut notes = list_used_instead(cx, entity);
    notes.extend(list_ruled_out_values(cx, entity));
    if needs_skinned_mesh(cx, entity) {
        notes.push(cx.text("editor.note.needs_skinned_mesh"));
    }
    notes.extend(list_missing_files(cx, entity));
    notes
}

fn list_used_instead(cx: &EditorContext, entity: EntityId) -> Vec<String> {
    let world = cx.world();
    let is_hidden = !world.is_shown(entity);
    let mut notes = Vec::new();
    let mut add_other = |used: Option<EntityId>, key| {
        if let Some(used) = used.filter(|used| *used != entity) {
            let name = [("name", entity_label(world, used).into())];
            notes.push(cx.text_with(key, name));
        }
    };
    if world.has::<DirectionalLight>(entity) && !is_hidden {
        add_other(world.find_drawn_sun(), "editor.note.other_sun");
    }
    if world.has::<Environment>(entity) {
        let environments = world.query::<(EntityId, &Environment)>();
        let used = environments.iter().next().map(|(used, _)| used);
        add_other(used, "editor.note.other_environment");
    }
    if world.has::<Camera>(entity) {
        let used = choose_active_camera(world).entity;
        add_other(used, "editor.note.other_camera");
    }
    if world.has::<Environment>(entity) && is_hidden {
        notes.push(cx.text("editor.note.hidden_environment"));
    }
    notes
}

fn list_ruled_out_values(cx: &EditorContext, entity: EntityId) -> Vec<String> {
    let mut notes = Vec::new();
    let world = cx.world();
    let lens = world.get::<Projection>(entity);
    if lens.is_some_and(|lens| lens.near_plane_m >= lens.far_plane_m) {
        notes.push(cx.text("editor.note.near_past_far"));
    }
    let spot = world.get::<SpotLight>(entity);
    if spot.is_some_and(|spot| spot.inner_cone_deg.0 > spot.outer_cone_deg.0) {
        notes.push(cx.text("editor.note.inner_past_outer"));
    }
    let layer = world.get::<Collider>(entity).map(|collider| collider.layer);
    let layers = &world.tuning::<PhysicsLayersParams>().layers;
    if let Some(layer) = layer.filter(|layer| !layer.is_empty() && !layers.contains_key(layer)) {
        let mut known: Vec<_> = layers.keys().map(|name| name.text()).collect();
        known.sort_unstable();
        let values = [
            ("layer", layer.text().into()),
            ("known", known.join(", ").into()),
        ];
        notes.push(cx.text_with("editor.note.unknown_layer", values));
    }
    notes
}

/// A model with bones is drawn by a `SkinnedMesh` only.
fn needs_skinned_mesh(cx: &EditorContext, entity: EntityId) -> bool {
    let world = cx.world();
    let Some(mesh) = world.get::<Mesh>(entity) else {
        return false;
    };
    let path = mesh.mesh_asset_path.as_deref();
    let model = path.and_then(|path| cx.runtime().assets().cooked_model(path));
    let has_bones = model.is_some_and(|model| model.skeleton_path.is_some());
    has_bones && !world.has::<SkinnedMesh>(entity)
}

fn list_missing_files(cx: &EditorContext, entity: EntityId) -> Vec<String> {
    let mut notes = Vec::new();
    for pool in cx.world().pools_of(entity) {
        let info = pool.info();
        let values = pool.read_json(entity, FieldFilter::Editable);
        let values = values.unwrap_or_default();
        let texts = info
            .fields
            .iter()
            .filter(|field| field.kind == FieldKind::String);
        for field in texts {
            let path = values[field.key].as_str().unwrap_or_default();
            if is_missing(cx, path) {
                let place = format!("{}.{}", info.name, field.key);
                let values = [("field", place.into()), ("path", path.into())];
                notes.push(cx.text_with("editor.note.missing_file", values));
            }
        }
    }
    notes
}

fn is_missing(cx: &EditorContext, path: &str) -> bool {
    let is_path = path.starts_with("engine://") || path.starts_with("game://");
    if !is_path || is_builtin_asset_path(path) {
        return false;
    }
    let (files, assets) = (cx.runtime().files(), cx.runtime().assets());
    let cooked = assets.cooked_path(path);
    !files.exists(path)
        && assets.cooked_model(path).is_none()
        && !cooked.is_some_and(|cooked| files.exists(&cooked))
}
