//! The camera of the character window. It knows neither heroes nor a window: it films whatever entity it is told to.

use plana_core::math::{Vec3, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{Camera, DepthOfField, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::hero::pose_heroes;

/// UI showcase: a place where the camera stands, seen from the one that it films
#[derive(Clone, Debug, Reflect)]
pub struct HeroCameraView {
    pub name: StringId,
    pub eye: Vec3,
    pub look_at: Vec3,
}

/// UI showcase: films one entity from one of its views
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct HeroCamera {
    pub views: Vec<HeroCameraView>,
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
    /// How much further away the camera starts at someone new
    #[field(default = 1.15)]
    pub arrive_scale: f32,
    #[field(transient)]
    pub target: Option<EntityRef>,
    /// The name of a HeroCameraView
    #[field(transient)]
    pub view: StringId,
    /// The target that it has cut to
    #[field(transient)]
    pub filmed: Option<EntityRef>,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
}

/// Cuts to someone new and arrives from a little further away; a new view moves the camera around the same one.
pub(crate) fn film_hero(
    time: Res<FixedTime>,
    entities: &Entities,
    mut cameras: Query<(EntityId, &mut HeroCamera, &mut DepthOfField)>,
    mut places: Query<&mut Transform>,
) {
    let Some((camera, film, focus)) = cameras.first_mut() else {
        return;
    };
    let mut views = film.views.iter();
    let Some(view) = views.find(|view| view.name == film.view).cloned() else {
        return;
    };
    let target = entities.resolve(&film.target);
    let Some(origin) = target.and_then(|target| Some(places.get(target)?.position)) else {
        return;
    };

    if film.filmed != film.target {
        film.look_at = view.look_at;
        film.eye = view.look_at + (view.eye - view.look_at) * film.arrive_scale;
        film.filmed = film.target;
    }
    let blend = smoothing_blend(film.follow_per_sec, time.delta_sec);
    film.eye = film.eye.lerp(view.eye, blend);
    film.look_at = film.look_at.lerp(view.look_at, blend);
    let sight = film.look_at - film.eye;
    if let Some(mut place) = places.get_mut(camera) {
        place.edit(|place| {
            place.position = origin.translated(film.eye);
            place.rotation = rotation_facing(sight);
        });
    }
    focus.focus_distance_m = sight.length();
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<HeroCamera>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, film_hero)
        .after(pose_heroes);
}
