//! The camera of a person who looks around apart from the game, and cameras of the scene that fly.

use std::collections::BTreeMap;

use plana_platform::input::{InputFrame, KeyCode};
use plana_platform::input_actions::InputBindingsParams;
use plana_render::camera::Camera as RenderCamera;
use plana_render_extract::{FlightInput, FlightKeys, RenderExtractor, ViewerCamera};
use plana_world::components::{FreeFlyCamera, Transform};
use plana_world::draw_pose::DrawnCamera;
use plana_world::world_systems::ActiveCamera;

use super::Runtime;

/// Where the viewer camera stood in each scene.
#[derive(Default)]
pub(super) struct ViewerPlaces {
    scene: Option<String>,
    left: BTreeMap<String, Transform>,
}

impl ViewerPlaces {
    /// The camera stands in the same scene, which has another name now.
    pub fn continue_scene_in(&mut self, left: Option<&str>, path: &str) {
        if self.scene.as_deref() == left {
            self.scene = Some(path.to_owned());
        }
    }
}

impl Runtime {
    pub fn viewer_camera(&self) -> &ViewerCamera {
        let extractor = self.world.service::<RenderExtractor>();
        &extractor.expect("every world draws").viewer_camera
    }
    pub fn viewer_camera_mut(&mut self) -> &mut ViewerCamera {
        let extractor = self.world.service_mut::<RenderExtractor>();
        &mut extractor.expect("every world draws").viewer_camera
    }

    /// What the view shows now, with or without a renderer.
    pub fn view_camera(&self) -> Option<RenderCamera> {
        let viewer = self.viewer_camera();
        if viewer.enabled {
            let view = self.game_view_size();
            viewer.render_camera(view.x / view.y)
        } else {
            self.drawn_camera()
        }
    }

    pub(super) fn place_viewer_camera(&mut self) {
        let camera = self.world.resource::<DrawnCamera>().cloned();
        let camera = camera.unwrap_or_default();
        let viewer = self.viewer_camera_mut();
        if viewer.enabled {
            viewer.place(&camera);
        }
    }

    /// Back to where it stood when the scene was last open; else it starts at the camera of the game.
    pub(super) fn move_viewer_camera_to_open_scene(&mut self) {
        let scene = self.scene.path.clone();
        if self.viewer_places.scene == scene {
            return;
        }
        let known = scene
            .as_ref()
            .and_then(|scene| self.viewer_places.left.get(scene))
            .cloned();
        let viewer = self.viewer_camera_mut();
        let left = match known {
            Some(pose) => {
                let left = viewer.pose.take();
                viewer.stand_at(pose.position, pose.rotation);
                left
            }
            None => viewer.leave(),
        };
        let places = &mut self.viewer_places;
        if let (Some(scene), Some(pose)) = (std::mem::replace(&mut places.scene, scene), left) {
            places.left.insert(scene, pose);
        }
    }

    /// So the view can keep turning past the edge of the monitor, and the pointer is back where it was after it.
    pub(super) fn lock_mouse_in_flight(&mut self, devices: &InputFrame) {
        let flies = devices.is_key_down(KeyCode::MouseRight);
        if flies && !self.platform.is_mouse_locked() {
            // The camera also turns without the lock.
            self.platform.lock_mouse();
        } else if !flies && self.platform.is_mouse_locked() {
            self.platform.unlock_mouse();
        }
    }

    /// Whether the keys move the camera that is drawn.
    pub(super) fn has_flying_camera(&self) -> bool {
        self.viewer_camera().enabled || {
            let active = self.world.resource::<ActiveCamera>();
            let camera = active.and_then(|active| active.entity);
            camera.is_some_and(|camera| self.world.has::<FreeFlyCamera>(camera))
        }
    }

    pub(super) fn fly_camera(&mut self, frame: &InputFrame, delta_sec: f64) {
        let shows_viewer = self.viewer_camera().enabled;
        let keys = if shows_viewer || self.simulation.paused {
            FlightKeys::WhileLooking
        } else {
            FlightKeys::Always
        };
        let input = FlightInput::read(self.world.tuning::<InputBindingsParams>(), frame, keys);
        if input.is_idle() {
            return;
        }
        if shows_viewer {
            self.viewer_camera_mut().fly(&input, delta_sec);
            return;
        }
        let active = self.world.resource::<ActiveCamera>();
        let Some(camera) = active.and_then(|active| active.entity) else {
            return;
        };
        let Some(controls) = self.world.get::<FreeFlyCamera>(camera).cloned() else {
            return;
        };
        if let Some(mut place) = self.world.get_mut::<Transform>(camera) {
            place.edit(|place| input.fly(place, &controls, delta_sec));
        }
    }
}
