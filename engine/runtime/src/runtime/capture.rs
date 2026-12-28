//! What a picture of the game was taken of, kept inside the picture so that a tool can bring the moment back.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldValue as _};
use plana_platform::build_info::BuildInfo;
use plana_render::camera::{Camera, Projection};
use plana_world::components::SequencePlayerRuntime;
use plana_world::entity::EntityId;

use super::Runtime;

/// Tools read no other version of `Runtime::capture_metadata`.
pub const CAPTURE_VERSION: i64 = 2;

/// The components that make a camera's picture.
const CAMERA_COMPONENTS: &[&str] = &[
    "Transform",
    "Camera",
    "Projection",
    "Exposure",
    "DepthOfField",
];

impl Runtime {
    pub fn capture_metadata(&mut self) -> Json {
        let camera = self.world.update_active_camera();
        let build = BuildInfo::read();
        let world = &self.world;
        let mut tuning = Json::object();
        for slot in world.tunings() {
            let values = world.tuning_in_play_to_json(slot.name, FieldFilter::Editable);
            tuning.set(slot.name, values);
        }
        json_object! {
            "version": CAPTURE_VERSION,
            "build": json_object! {
                "commit": build.commit,
                "dirty": build.dirty,
                "config": build.config,
            },
            "game_module": self.game_name(),
            "scene": self.scene_path(),
            "unsaved_scene_edit_entities": self.scene_edits().len(),
            "material_overrides": self.changed_material_looks().len(),
            "frame": self.stats.frames,
            "sim_tick": self.simulation.tick,
            "random_seed": world.entities().seed(),
            "fixed_tick_hz": self.config.tick_hz,
            "sim_paused": self.is_paused(),
            "time_sec": self.rewind_position().current_sec,
            "drawn_camera": self.camera_of_last_picture().map_or(Json::Null, |camera| view_to_json(&camera)),
            "camera": camera.map_or(Json::Null, |camera| self.camera_to_json(camera)),
            "sequences": self.started_sequences_to_json(),
            "tuning": tuning,
        }
    }

    fn camera_to_json(&self, camera: EntityId) -> Json {
        let mut entity = self.world.entity_to_json(camera, FieldFilter::Saved);
        entity["components"]
            .members_mut()
            .retain(|name, _| CAMERA_COMPONENTS.contains(&name.as_str()));
        entity
    }

    fn started_sequences_to_json(&self) -> Json {
        let world = &self.world;
        let players = world
            .query::<(EntityId, &SequencePlayerRuntime)>()
            .into_iter();
        let started = players.filter(|(_, run)| run.started);
        let sequences: Vec<_> = started
            .filter_map(|(player, run)| {
                Some(json_object! {
                    "uuid": world.entities().uuid(player)?.to_string(),
                    "time_sec": run.time_sec,
                    "playing": run.playing,
                })
            })
            .collect();
        sequences.into()
    }
}

fn view_to_json(camera: &Camera) -> Json {
    let mut view = json_object! {
        "position": camera.world_origin.to_json(FieldFilter::All),
        "forward": camera.forward.to_json(FieldFilter::All),
        "up": camera.up.to_json(FieldFilter::All),
        "orthographic": matches!(camera.projection, Projection::Orthographic { .. }),
    };
    match camera.projection {
        Projection::Perspective { fov_y_radians } => {
            view.set("fov_y_deg", fov_y_radians.to_degrees());
        }
        Projection::Orthographic { height_m } => view.set("orthographic_height_m", height_m),
    }
    view
}
