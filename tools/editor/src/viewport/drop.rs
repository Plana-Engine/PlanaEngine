//! Puts files of the Content Browser into the scene.

use plana_agent::asset_import::model_components;
use plana_core::asset_path::PREFAB_SUFFIX;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::uuid::Uuid;

use super::is_pointer_on_viewport;
use super::moving::position_to_json;
use crate::content_kind::{describe_file_name, find_content_kind};
use crate::context::EditorContext;
use crate::names::PARTICLE_EFFECT_SUFFIX;
use crate::panels::Panels;

/// The command that spawns the file there, and its parameters.
fn describe_spawn(cx: &EditorContext, path: &str, place: WorldPosition) -> (&'static str, Json) {
    let position = position_to_json(place);
    if path.ends_with(PREFAB_SUFFIX) {
        let params = json_object! { "Path": path, "Position": position };
        return ("prefab_spawn", params);
    }
    let components = if path.ends_with(PARTICLE_EFFECT_SUFFIX) {
        // Its particles start toward its forward, which points up here.
        let upward = Json::from(vec![90.0, 0.0, 0.0]);
        json_object! {
            "Transform": json_object! { "Position": position, "Rotation": upward },
            "ParticleEffect": json_object! { "EffectPath": path },
        }
    } else {
        let model = cx.runtime().assets().cooked_model(path);
        let mut components = model_components(path, &model.unwrap_or_default());
        components.set("Transform", json_object! { "Position": position });
        components
    };
    let params = json_object! { "Name": describe_file_name(path), "Components": components };
    ("entity_spawn", params)
}

impl EditorContext<'_> {
    pub fn drop_on_viewport(&mut self, panels: &Panels, path: &str) {
        // An entity of the Outliner can be dropped too, and that is no file.
        if !path.contains("://") || !is_pointer_on_viewport(self, panels) {
            return;
        }
        let Some((pointer, view)) = self.shell.pointer().zip(self.viewport_view()) else {
            return;
        };
        let place = self.find_place_along(&view.ray_through(pointer));
        self.place_content(path, self.viewport.snapping.snap_place(place));
    }

    pub(crate) fn place_content(&mut self, path: &str, place: WorldPosition) {
        let name = describe_file_name(path);
        if !find_content_kind(path).is_some_and(|kind| kind.places) {
            self.say_with("editor.content.drag_to_field", [("name", name.into())]);
            return;
        }
        let (command, params) = describe_spawn(self, path, place);
        let Ok(spawned) = self.invoke(command, &params) else {
            return;
        };
        let uuid = spawned.get("Uuid").as_str().and_then(Uuid::parse);
        self.select_uuids(uuid.as_slice());
        self.desk.picked_file = None;
        let WorldPosition { x, y, z } = place;
        let position = format!("({x:.2}, {y:.2}, {z:.2})");
        let values = [("name", name.into()), ("position", position.into())];
        self.say_with("editor.content.spawned", values);
    }
}
