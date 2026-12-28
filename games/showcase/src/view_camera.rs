//! Films a level from the places listed on the camera and glides from one to the next. The screen lists the views and
//! picks one with `showcase.choose_view`.

use plana_core::angle::Degrees;
use plana_core::asset_path::UiScreenPath;
use plana_core::math::{Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{OpenScreenRequest, UiActionMessage};
use plana_world::components::{Camera, DepthOfField, Projection, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::{Component, Reflect};

use crate::material_showcase::aged_units::choose_unit;

pub const CHOOSE_VIEW: &str = "showcase.choose_view";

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
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
    #[field(default = Degrees(35.0), transient)]
    pub fov_y: Degrees,
}

/// What the screens bind.
pub mod shown {
    use plana_core::math::Vec3;
    use plana_world::{Reflect, Resource};

    /// Showcase: a view to pick
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct CameraViewItem {
        pub name_key: String,
        pub current: bool,
    }

    /// Showcase: the chosen view
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct ViewCamera {
        #[field(transient, read_only)]
        pub view: u32,
        /// What the views are measured from
        #[field(transient, read_only)]
        pub origin: Vec3,
        #[field(transient, read_only)]
        pub views: Vec<CameraViewItem>,
    }
}

pub(crate) fn choose_view(
    actions: Messages<UiActionMessage>,
    cameras: Query<&ViewCamera>,
    mut shown: ResMut<shown::ViewCamera>,
) {
    let Some(camera) = cameras.first() else {
        return;
    };
    for message in actions.iter() {
        if message.action.text() == CHOOSE_VIEW
            && let Some(view) = message.row.map(|row| row.item)
            && (view as usize) < camera.views.len()
        {
            shown.view = view;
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
    mut shown: ResMut<shown::ViewCamera>,
    mut screens: Sender<OpenScreenRequest>,
) {
    let Some((film, mut place, lens, focus)) = cameras.first_mut() else {
        return;
    };
    let chosen = shown.view as usize;
    let Some(view) = film.views.get(chosen).cloned() else {
        return;
    };
    let items = film.views.iter().enumerate();
    shown.views = items
        .map(|(index, view)| shown::CameraViewItem {
            name_key: format!("camera_view.{}", view.name),
            current: index == chosen,
        })
        .collect();

    let blend = if film.placed {
        smoothing_blend(film.follow_per_sec, time.delta_sec)
    } else {
        screens.send(OpenScreenRequest {
            path: film.screen.clone(),
        });
        film.placed = true;
        1.0
    };
    film.eye = film.eye.lerp(shown.origin + view.eye, blend);
    film.look_at = film.look_at.lerp(shown.origin + view.look_at, blend);
    film.fov_y = film.fov_y.lerp(view.fov_y, blend);
    let sight = film.look_at - film.eye;
    place.edit(|place| {
        place.position = WorldPosition::default().translated(film.eye);
        place.rotation = rotation_facing(sight);
    });
    lens.fov_y_deg = film.fov_y;
    focus.focus_distance_m = sight.length();
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ViewCamera>();
    types.resource::<shown::ViewCamera>();
    types.ui_action(CHOOSE_VIEW);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_view);
    systems
        .add(SystemStage::Gameplay, film_view)
        .after(step_camera_rigs)
        .after(choose_unit);
}
