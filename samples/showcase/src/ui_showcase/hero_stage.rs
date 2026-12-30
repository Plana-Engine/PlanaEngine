//! The stage of the character window: the camera has a place for each tab.

use plana_core::math::{Vec3, rotation_facing, smoothing_blend};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{Camera, DepthOfField, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::hero::{Hero, find_hero_at};
use super::hero_acting::act_hero;
use super::hero_view_model::{HeroSelection, HeroTab};

/// UI showcase: where the camera stands for a tab, seen from the hero
#[derive(Clone, Debug, Reflect)]
pub struct HeroCameraView {
    pub tab: HeroTab,
    pub eye: Vec3,
    pub look_at: Vec3,
}

/// UI showcase: films the hero that the character window shows
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct HeroCamera {
    pub views: Vec<HeroCameraView>,
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
    /// How much further away the camera starts at a new hero
    #[field(default = 1.15)]
    pub arrive_scale: f32,
    #[field(transient)]
    pub hero_changes: u32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
}

/// Cuts to a new hero and arrives from a little further away; a new tab moves the camera on the same stage.
pub(crate) fn film_hero(
    time: Res<FixedTime>,
    selection: Res<HeroSelection>,
    heroes: Query<(EntityId, &Hero)>,
    mut cameras: Query<(EntityId, &mut HeroCamera, &mut DepthOfField)>,
    mut places: Query<&mut Transform>,
) {
    let Some((camera, film, focus)) = cameras.first_mut() else {
        return;
    };
    let mut views = film.views.iter();
    let Some(view) = views.find(|view| view.tab == selection.tab).cloned() else {
        return;
    };
    let hero = find_hero_at(selection.hero, heroes.iter());
    let Some(stage) = hero.and_then(|hero| Some(places.get(hero)?.position)) else {
        return;
    };

    if !film.placed || film.hero_changes != selection.hero_changes {
        film.look_at = view.look_at;
        film.eye = view.look_at + (view.eye - view.look_at) * film.arrive_scale;
        film.hero_changes = selection.hero_changes;
        film.placed = true;
    }
    let blend = smoothing_blend(film.follow_per_sec, time.delta_sec);
    film.eye = film.eye.lerp(view.eye, blend);
    film.look_at = film.look_at.lerp(view.look_at, blend);
    let sight = film.look_at - film.eye;
    if let Some(mut place) = places.get_mut(camera) {
        place.edit(|place| {
            place.position = stage.translated(film.eye);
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
        .after(act_hero);
}
