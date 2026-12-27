//! The camera of the picture, its focus and the look that the post-process volumes give it.

use plana_anim::shown_pose::ShownPoses;
use plana_asset::humanoid::BoneId;
use plana_core::angle::Radians;
use plana_core::math::{Mat4, Vec3, mix, smoothing_blend};
use plana_render::camera::{Camera as RenderCamera, Projection as RenderProjection};
use plana_render::scene::RenderScene;
use plana_world::SystemParam;
use plana_world::components::{
    Camera, DepthOfField, DepthOfFieldRuntime, Environment, Exposure, FreeFlyCamera,
    GlobalTransform, Projection, ProjectionKind, Transform,
};
use plana_world::draw_pose::DrawnCamera;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::time::FrameTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;

use crate::frame::{Frame, Shown, each_visible};
use crate::post_process::{PostProcess, PostProcessVolume};
use crate::toon::Toon;

const MIN_FOCUS_DISTANCE_M: f32 = 0.05;

/// The camera of a person who looks around in the Editor.
#[derive(Clone, Debug, Default)]
pub struct ViewerCamera {
    pub enabled: bool,
    /// None until it is first drawn: it starts at the camera of the game.
    pub pose: Option<Transform>,
    pub controls: FreeFlyCamera,
    /// Its own lens: what is set on the game camera shows in the game.
    pub lens: Projection,
    pub cut_serial: u32,
}

impl ViewerCamera {
    pub(crate) fn place(&mut self, game_camera: &DrawnCamera) -> &Transform {
        self.pose.get_or_insert_with(|| {
            self.cut_serial = self.cut_serial.wrapping_add(1);
            let mut pose = Transform::default();
            if game_camera.entity.is_some() {
                pose.position = game_camera.pose.position;
                pose.rotation = game_camera.pose.rotation;
            } else {
                pose.position = RenderCamera::default().world_origin;
            }
            pose
        })
    }

    pub(crate) fn show(&self, scene: &mut RenderScene) {
        let Some(pose) = &self.pose else {
            return;
        };
        let pose = GlobalTransform {
            position: pose.position,
            rotation: pose.rotation,
            ..GlobalTransform::default()
        };
        scene.camera = render_camera(&pose, &self.lens, scene.camera.aspect_ratio);
        scene.camera_cut_key = cut_key(Viewer::Editor, self.cut_serial);
        scene.post_process.depth_of_field.enabled = false;
        scene.post_process.motion_blur.enabled = false;
    }
}

enum Viewer {
    Game = 1,
    Editor = 2,
}

fn cut_key(viewer: Viewer, serial: u32) -> u64 {
    (viewer as u64) << 32 | u64::from(serial)
}

pub fn render_camera(pose: &GlobalTransform, lens: &Projection, aspect_ratio: f32) -> RenderCamera {
    RenderCamera {
        world_origin: pose.position,
        forward: pose.forward(),
        up: pose.up(),
        projection: match lens.kind {
            ProjectionKind::Perspective => RenderProjection::Perspective {
                fov_y_radians: Radians::from(lens.fov_y_deg).0,
            },
            ProjectionKind::Orthographic => RenderProjection::Orthographic {
                height_m: lens.orthographic_height_m,
            },
        },
        aspect_ratio,
        near_plane_m: lens.near_plane_m,
        far_plane_m: lens.far_plane_m.max(lens.near_plane_m + 1.0),
    }
}

/// The Toon of the scene's Environment.
#[derive(SystemParam)]
pub(crate) struct SceneToon<'w> {
    environments: Query<'w, (&'static Environment, Option<&'static Toon>)>,
}

impl SceneToon<'_> {
    pub fn get(&self) -> Toon {
        let toon = self.environments.first().and_then(|(_, toon)| toon);
        toon.cloned().unwrap_or_default()
    }
}

/// What a camera can focus on.
#[derive(SystemParam)]
pub(crate) struct FocusTargets<'w> {
    entities: &'w Entities,
    places: Query<'w, &'static GlobalTransform>,
    poses: ShownPoses<'w>,
    toon: SceneToon<'w>,
}

impl FocusTargets<'_> {
    /// Along the view; None without a target.
    fn distance_m(&self, camera: &GlobalTransform, lens: &DepthOfField) -> Option<f32> {
        let target = self.entities.resolve(&lens.focus_target)?;
        let place = self.places.get(target)?;
        let face = self.face_offset(target, place).unwrap_or(Vec3::ZERO);
        let to_target = place.position.translated(face).offset_from(camera.position);
        let distance_m = to_target.as_vec3().dot(camera.forward());
        distance_m
            .is_finite()
            .then(|| distance_m.max(MIN_FOCUS_DISTANCE_M))
    }

    /// Of a character's face from its entity.
    fn face_offset(&self, target: EntityId, place: &GlobalTransform) -> Option<Vec3> {
        let head = self.poses.avatar(target)?.bones[BoneId::Head as usize].joint_index?;
        let head = self.poses.model_matrices(target).get(head as usize)?;
        let to_world =
            Mat4::from_scale_rotation_translation(place.scale, place.rotation, Vec3::ZERO);
        let lift_m = self.toon.get().face.center_height_m * place.scale.y.abs();
        Some((to_world * head.0[3]).xyz() + place.rotation * Vec3::UP * lift_m)
    }
}

type FocusingCamera = (
    &'static DepthOfField,
    &'static GlobalTransform,
    Option<&'static Camera>,
    &'static mut DepthOfFieldRuntime,
);

pub(crate) fn camera_focus(
    time: Res<FrameTime>,
    targets: FocusTargets,
    mut cameras: Query<FocusingCamera>,
) {
    const LONGEST_FRAME_SEC: f64 = 0.25;
    let delta_sec = time.delta_sec.clamp(0.0, LONGEST_FRAME_SEC) as f32;
    for (lens, place, camera, focus) in &mut cameras {
        let cut_serial = camera.map_or(0, |camera| camera.cut_serial);
        let wanted_m = targets
            .distance_m(place, lens)
            .unwrap_or(lens.focus_distance_m);
        let follows = lens.focus_target.is_set()
            && lens.focus_smoothing_per_sec > 0.0
            && focus.focus_distance_m > 0.0
            && focus.focus_distance_m.is_finite()
            && focus.cut_serial == cut_serial;
        focus.focus_distance_m = if follows {
            let blend = smoothing_blend(lens.focus_smoothing_per_sec, delta_sec);
            mix(focus.focus_distance_m, wanted_m, blend)
        } else {
            wanted_m
        };
        focus.cut_serial = cut_serial;
    }
}

type Lens = (
    &'static Camera,
    Option<&'static DepthOfField>,
    Option<&'static DepthOfFieldRuntime>,
    Option<&'static Exposure>,
    Option<&'static PostProcess>,
);

#[derive(SystemParam)]
pub(crate) struct Lenses<'w> {
    cameras: Query<'w, Lens>,
    targets: FocusTargets<'w>,
    volumes: Shown<'w, PostProcessVolume>,
}

impl Lenses<'_> {
    /// Sets the camera of the game, and gives its own look; the defaults without a camera.
    pub fn extract_camera(&self, drawn: &DrawnCamera, scene: &mut RenderScene) -> PostProcess {
        scene.post_process.camera_exposure_ev100 = Exposure::default().ev100;
        let lens = drawn.entity.and_then(|entity| self.cameras.get(entity));
        let Some((_, depth_of_field, focus, exposure, post_process)) = lens else {
            return PostProcess::default();
        };
        scene.camera = render_camera(&drawn.pose, &drawn.projection, scene.camera.aspect_ratio);
        scene.camera_cut_key = cut_key(Viewer::Game, drawn.view_cut_serial);
        if let Some(lens) = depth_of_field {
            let settings = &mut scene.post_process.depth_of_field;
            settings.enabled = true;
            settings.focus_distance_m = self
                .focus_distance_m(drawn, lens, focus)
                .max(MIN_FOCUS_DISTANCE_M);
            settings.aperture_f_stop = lens.aperture_f_stop;
            settings.sensor_height_mm = lens.sensor_height_mm;
        }
        if let Some(exposure) = exposure {
            scene.post_process.camera_exposure_ev100 = exposure.ev100;
        }
        post_process.cloned().unwrap_or_default()
    }

    /// The followed distance to the target, or the lens's own distance without a target in the scene.
    fn focus_distance_m(
        &self,
        drawn: &DrawnCamera,
        lens: &DepthOfField,
        focus: Option<&DepthOfFieldRuntime>,
    ) -> f32 {
        let followed_m = focus
            .filter(|focus| lens.focus_target.is_set() && focus.focus_distance_m > 0.0)
            .map(|focus| focus.focus_distance_m);
        followed_m
            .or_else(|| self.targets.distance_m(&drawn.pose, lens))
            .unwrap_or(lens.focus_distance_m)
    }

    /// Puts the volumes around the drawn camera, which may be the Editor's, over `look`.
    pub fn blend_volumes(&self, frame: &Frame, scene: &RenderScene, look: &mut PostProcess) {
        let weights = each_visible!(self.volumes).map(|(entity, place, volume)| {
            let place = frame.drawn_at(entity, place);
            let weight = volume.weight_at(&place, scene.camera.world_origin);
            (entity, volume, weight)
        });
        let mut active: Vec<_> = weights.filter(|&(_, _, weight)| weight > 0.0).collect();
        // The UUID only keeps equal priorities in one order between runs.
        active.sort_by_key(|&(entity, volume, _)| (volume.priority, frame.entities.uuid(entity)));
        for (_, volume, weight) in active {
            volume.blend_over(look, weight);
        }
    }
}
