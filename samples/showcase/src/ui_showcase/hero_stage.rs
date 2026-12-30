//! The Model of the stage: which hero stands on it, how far it is turned and what it says, and the camera that films it.
//! Nothing here knows of a window: whoever wants something else on the stage changes `HeroStage`.

use plana_core::angle::Degrees;
use plana_core::math::{Vec3, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{Camera, DepthOfField, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect, Resource};

use super::hero::{Hero, find_hero_at};
use super::hero_acting::act_hero;

/// The page whose camera films the stage.
pub(super) const PAGE: &str = "character";

/// UI showcase: the hero on the stage
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroStage {
    /// Its place in the order of the heroes, from 0
    #[field(transient, read_only)]
    pub hero: u32,
    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub turn: Degrees,
    /// The name of a HeroCameraView
    #[field(transient, read_only)]
    pub view: StringId,
    /// The one of its lines that the hero speaks
    #[field(transient, read_only)]
    pub line: Option<u32>,
}

impl HeroStage {
    pub(super) fn show(&mut self, hero: u32) {
        self.hero = hero;
        self.turn = Degrees(0.0);
        self.hero_changes += 1;
    }
}

/// UI showcase: a place where the camera stands, seen from the hero
#[derive(Clone, Debug, Reflect)]
pub struct HeroCameraView {
    pub name: StringId,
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

/// Cuts to a new hero and arrives from a little further away; a new view moves the camera on the same stage.
pub(crate) fn film_hero(
    time: Res<FixedTime>,
    stage: Res<HeroStage>,
    heroes: Query<(EntityId, &Hero)>,
    mut cameras: Query<(EntityId, &mut HeroCamera, &mut DepthOfField)>,
    mut places: Query<&mut Transform>,
) {
    let Some((camera, film, focus)) = cameras.first_mut() else {
        return;
    };
    let mut views = film.views.iter();
    let Some(view) = views.find(|view| view.name == stage.view).cloned() else {
        return;
    };
    let hero = find_hero_at(stage.hero, heroes.iter());
    let Some(origin) = hero.and_then(|hero| Some(places.get(hero)?.position)) else {
        return;
    };

    if !film.placed || film.hero_changes != stage.hero_changes {
        film.look_at = view.look_at;
        film.eye = view.look_at + (view.eye - view.look_at) * film.arrive_scale;
        film.hero_changes = stage.hero_changes;
        film.placed = true;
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
    types.resource::<HeroStage>();
    types.component::<HeroCamera>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, film_hero)
        .after(act_hero);
}
