//! The Materials section of Details: the look of each material that the selected entity is drawn with.

use plana_agent::material_files::check_material_can_be_saved;
use plana_asset::builtin_primitives::{GRID_MATERIAL_PATH, is_builtin_mesh_path};
use plana_asset::material::Material;
use plana_asset::material_rule::MaterialLook;
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect as _};
use plana_runtime::runtime::Runtime;
use plana_world::components::{MaterialOverride, Mesh};
use plana_world::entity::EntityId;

use crate::context::EditorContext;
use crate::fields::{FieldButton, FieldOwner, FieldRows, Level, Section};
use crate::names::file_name;
use crate::selection::is_under;

const SECTION: &str = "Materials";

/// Those of a mesh, or of all meshes of a model. A mesh that still loads has none yet.
fn list_mesh_materials(runtime: &Runtime, mesh: &str) -> Vec<String> {
    let assets = runtime.assets();
    let model = assets.cooked_model(mesh);
    let meshes: Vec<&str> = match &model {
        Some(model) => {
            let meshes = model.nodes.iter();
            meshes
                .filter_map(|node| node.mesh_path.as_deref())
                .collect()
        }
        None if mesh.is_empty() || is_builtin_mesh_path(mesh) => Vec::new(),
        None => vec![mesh],
    };
    let loaded = meshes
        .into_iter()
        .map(|mesh| assets.load::<MeshAsset>(mesh));
    let paths = loaded.flat_map(|mesh| {
        mesh.get()
            .map_or_else(Vec::new, |mesh| mesh.material_paths.clone())
    });
    paths.filter(|path| !path.is_empty()).collect()
}

/// The materials that the entity and those under it are drawn with, in the order found.
fn list_entity_materials(cx: &EditorContext, selected: EntityId) -> Vec<String> {
    let world = cx.world();
    let mut found = Vec::new();
    let drawn = world.query::<(EntityId, &Mesh, Option<&MaterialOverride>)>();
    for (entity, mesh, replaced) in &drawn {
        if !is_under(world, entity, selected) {
            continue;
        }
        let replaced = replaced.map(|replaced| replaced.material_asset_path.as_str());
        let materials = match replaced.filter(|path| !path.is_empty()) {
            Some(GRID_MATERIAL_PATH) => Vec::new(),
            Some(path) => vec![path.to_owned()],
            None => list_mesh_materials(cx.runtime(), mesh.mesh_asset_path.as_str()),
        };
        for path in materials {
            if !found.contains(&path) {
                found.push(path);
            }
        }
    }
    found
}

/// The look that is drawn now; `None` until the material is loaded.
pub(crate) fn read_material_look(runtime: &Runtime, path: &str) -> Option<Json> {
    let cooked = runtime.assets().load::<Material>(path);
    let edited = runtime.material_overrides().get(path);
    let material = edited.or(cooked.get().map(AsRef::as_ref))?;
    Some(MaterialLook::of(&material.record).to_json(FieldFilter::Saved))
}

pub(crate) fn add_material_rows(cx: &EditorContext, rows: &mut FieldRows, selected: EntityId) {
    let materials = list_entity_materials(cx, selected);
    let count = [("count", materials.len().into())];
    let title = cx.text_with("editor.details.materials", count);
    if materials.is_empty() || !rows.add_opener(Level::Section, SECTION.to_owned(), title) {
        return;
    }
    let runtime = cx.runtime();
    let unsaved = runtime.unsaved_material_looks();
    for path in materials {
        let cooked = runtime.assets().load::<Material>(&path);
        let has_failed = cooked.error().is_some();
        let Some(look) = read_material_look(runtime, &path).or(has_failed.then(Json::object))
        else {
            continue;
        };
        let source_name = cooked.get().map_or("", |material| &material.source_name);
        let name = if source_name.is_empty() {
            file_name(&path)
        } else {
            source_name
        };
        let is_unsaved = unsaved.contains_key(&path);
        let note = if has_failed {
            Some("editor.details.material_failed")
        } else if check_material_can_be_saved(runtime, &path, source_name).is_err() {
            Some("editor.details.material_unsavable")
        } else {
            is_unsaved.then_some("editor.details.material_changed")
        };
        let label = note.map_or_else(
            || name.to_owned(),
            |note| cx.text_with(note, [("name", name.into())]),
        );
        if !rows.add_opener(Level::Group, format!("{SECTION}/{path}"), label) || has_failed {
            continue;
        }
        let owner = FieldOwner::Material(path);
        let section = Section {
            name: SECTION,
            label: String::new(),
            owner: owner.clone(),
            path: &[],
            is_removable: false,
        };
        for field in &MaterialLook::info().fields {
            rows.add_field(&section, field, &look);
        }
        if is_unsaved {
            let save = cx.text("editor.details.save_material");
            rows.add_button(owner.clone(), FieldButton::Save, save);
            let reset = cx.text("editor.details.reset_material");
            rows.add_button(owner, FieldButton::Reset, reset);
        }
    }
}

impl EditorContext<'_> {
    pub(crate) fn save_material(&mut self, path: &str) {
        let Ok(saved) = self.invoke("material_save", &json_object! { "Path": path }) else {
            return;
        };
        let file = saved.get("File");
        self.say_with("editor.status.saved", [("name", file.clone())]);
        // The game's files are cooked again right away.
        if file
            .as_str()
            .is_some_and(|file| file.starts_with("engine://"))
        {
            let note = self.text("editor.status.shown_after_build");
            self.add_status(&format!("; {note}"));
        }
    }
}
