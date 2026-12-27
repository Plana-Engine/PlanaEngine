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
        let drawn_camera = self.picture_camera().or_else(|| self.drawn_camera());
        let mut tuning = Json::object();
        for slot in world.tunings() {
            let values = world.tuning_to_json(slot.name, FieldFilter::Editable);
            tuning.set(slot.name, values);
        }
        json_object! {
            "Version": CAPTURE_VERSION,
            "Build": json_object! {
                "Commit": build.commit,
                "Dirty": build.dirty,
                "Config": build.config,
            },
            "GameModule": self.game_name().unwrap_or_default(),
            "Scene": self.scene_path().unwrap_or_default(),
            "UnsavedSceneEditEntities": self.scene_edits().len(),
            "MaterialOverrides": self.changed_material_looks().len(),
            "Frame": self.stats.frames,
            "SimTick": self.simulation.tick,
            "RandomSeed": world.entities().seed(),
            "FixedTickHz": self.config.tick_hz,
            "SimPaused": self.is_paused(),
            "TimeSec": self.rewind_position().current_sec,
            "DrawnCamera": drawn_camera.map_or(Json::Null, |camera| view_to_json(&camera)),
            "Camera": camera.map_or(Json::Null, |camera| self.camera_to_json(camera)),
            "Sequences": self.started_sequences_to_json(),
            "Tuning": tuning,
        }
    }

    fn camera_to_json(&self, camera: EntityId) -> Json {
        let mut entity = self.world.entity_to_json(camera, FieldFilter::Saved);
        entity
            .entry("Components")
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
                    "Uuid": world.entities().uuid(player)?.to_string(),
                    "TimeSec": run.time_sec,
                    "Playing": run.playing,
                })
            })
            .collect();
        sequences.into()
    }
}

fn view_to_json(camera: &Camera) -> Json {
    let mut view = json_object! {
        "Position": camera.world_origin.to_json(FieldFilter::All),
        "Forward": camera.forward.to_json(FieldFilter::All),
        "Up": camera.up.to_json(FieldFilter::All),
        "Orthographic": matches!(camera.projection, Projection::Orthographic { .. }),
    };
    match camera.projection {
        Projection::Perspective { fov_y_radians } => {
            view.set("FovYDeg", fov_y_radians.to_degrees());
        }
        Projection::Orthographic { height_m } => view.set("OrthographicHeightM", height_m),
    }
    view
}
