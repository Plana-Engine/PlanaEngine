//! Films a level from the places listed on the camera and glides from one to the next. The screen lists the views and
//! picks one with `camera_view.choose`.

use plana_core::angle::Degrees;
use plana_core::asset_path::UiScreenPath;
use plana_core::math::{Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, OpenScreenRequest, UiActions};
use plana_world::components::{Camera, DepthOfField, Projection, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect, ViewModel};

use crate::material_showcase::aged_units::choose_unit;

/// Showcase: a place the camera films from
#[derive(Clone, Debug, Reflect)]
pub struct CameraView {
    /// Its text is the key camera_view.<Name>
    pub name: StringId,
    /// From the origin that the level sets
    pub eye: Vec3,
    pub look_at: Vec3,
    #[field(default = Degrees(35.0))]
    pub fov_y: Degrees,
}

/// Showcase: films a level from one of its views and opens the screen
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ViewCamera {
    pub screen: UiScreenPath,
    pub views: Vec<CameraView>,
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    /// The chosen one, from 0
    #[field(transient)]
    pub view: u32,
    /// What the views are measured from
    #[field(transient)]
    pub origin: Vec3,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
    #[field(default = Degrees(35.0), transient)]
    pub fov_y: Degrees,
}

/// What the player does with the camera.
#[derive(Clone, Debug, UiActions)]
pub enum CameraViewAction {
    Choose(UiRowPlace),
}

pub(crate) fn choose_view(actions: Actions<CameraViewAction>, mut cameras: Query<&mut ViewCamera>) {
    let Some(camera) = cameras.first_mut() else {
        return;
    };
    for CameraViewAction::Choose(row) in actions.iter() {
        if (row.item as usize) < camera.views.len() {
            camera.view = row.item;
        }
    }
}

fn film_view(
    time: Res<FixedTime>,
    mut cameras: Query<(
        &mut ViewCamera,
        &mut Transform,
        &mut Projection,
        &mut DepthOfField,
    )>,
    mut screens: Sender<OpenScreenRequest>,
) {
    let Some((film, mut place, lens, focus)) = cameras.first_mut() else {
        return;
    };
    let Some(view) = film.views.get(film.view as usize).cloned() else {
        return;
    };
    let blend = if film.placed {
        smoothing_blend(film.follow_per_sec, time.delta_sec)
    } else {
        screens.send(OpenScreenRequest {
            path: film.screen.clone(),
        });
        film.placed = true;
        1.0
    };
    film.eye = film.eye.lerp(film.origin + view.eye, blend);
    film.look_at = film.look_at.lerp(film.origin + view.look_at, blend);
    film.fov_y = film.fov_y.lerp(view.fov_y, blend);
    let sight = film.look_at - film.eye;
    place.edit(|place| {
        place.position = WorldPosition::default().translated(film.eye);
        place.rotation = rotation_facing(sight);
    });
    lens.fov_y_deg = film.fov_y;
    focus.focus_distance_m = sight.length();
}

/// Showcase: a view to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct CameraViewItem {
    pub name_key: String,
    pub current: bool,
}

/// Showcase: the views to film the level from
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ViewCameraViewModel {
    pub views: Vec<CameraViewItem>,
}

fn view_view_camera(cameras: Query<&ViewCamera>) -> ViewCameraViewModel {
    let Some(camera) = cameras.first() else {
        return ViewCameraViewModel::default();
    };
    let views = (0..)
        .zip(&camera.views)
        .map(|(index, view)| CameraViewItem {
            name_key: format!("camera_view.{}", view.name),
            current: index == camera.view,
        });
    ViewCameraViewModel {
        views: views.collect(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ViewCamera>();
    types.ui_actions::<CameraViewAction>();
    types.view_model(view_view_camera);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_view);
    systems
        .add(SystemStage::Gameplay, film_view)
        .after(step_camera_rigs)
        .after(choose_unit);
}
