//! The 3D View of the character window: the camera has a place for each tab, and the face follows the voice line.

use plana_anim::components::{AnimationMontageRequest, Expression, MontageSlot};
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Quat, Vec3, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{Camera, DepthOfField, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect};

use super::hero::{Hero, HeroLine, find_hero_at};
use super::hero_view_model::{HeroSelection, HeroTab, PAGE, use_hero_buttons};
use super::ui_pages::UiPages;
use super::workbench_view_3d::film_bench;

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

/// UI showcase: the hero on the stage shows the mood of the voice line
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Expression))]
pub struct HeroFace {
    /// Where the hero looks before it is turned
    pub yaw: Degrees,
    #[field(default = 6.0)]
    pub follow_per_sec: f32,
    /// Relaxed weight while no line is read
    pub smile: f32,
}

/// UI showcase: the hero greets when it steps into view
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Hero))]
pub struct HeroGreeting {
    /// State of the hero's animation graph
    pub state_name: StringId,
    #[field(transient)]
    pub on_stage: bool,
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

/// The voice line that the chosen hero reads now.
fn line_of<'a>(hero: &'a Hero, selection: &HeroSelection) -> Option<&'a HeroLine> {
    let line = hero.lines.get(selection.line as usize);
    line.filter(|_| selection.tab == HeroTab::Record)
}

fn act_hero(
    time: Res<FixedTime>,
    selection: Res<HeroSelection>,
    mut heroes: Query<(EntityId, &Hero, &HeroFace, &mut Transform, &mut Expression)>,
) {
    let all = heroes.iter().map(|(entity, hero, ..)| (entity, hero));
    let chosen = find_hero_at(selection.hero, all);
    for (entity, hero, acting, mut place, face) in &mut heroes {
        let is_chosen = chosen == Some(entity);
        let blend = smoothing_blend(acting.follow_per_sec, time.delta_sec);
        let line = line_of(hero, &selection).filter(|_| is_chosen);
        let [happy, relaxed, sad, surprised] = line.map_or([0.0, acting.smile, 0.0, 0.0], |line| {
            [line.happy, line.relaxed, line.sad, line.surprised]
        });
        face.happy_weight = face.happy_weight.lerp(happy, blend);
        face.relaxed_weight = face.relaxed_weight.lerp(relaxed, blend);
        face.sad_weight = face.sad_weight.lerp(sad, blend);
        face.surprised_weight = face.surprised_weight.lerp(surprised, blend);

        let turn = if is_chosen {
            selection.turn
        } else {
            Degrees(0.0)
        };
        let facing = Quat::from_axis_angle(Vec3::Y, Radians::from(acting.yaw + turn).0);
        place.edit(|place| place.rotation = place.rotation.slerp(facing, blend));
    }
}

/// Greets every time the hero steps into view: when the page opens and when another hero is chosen.
fn greet_hero(
    entities: &Entities,
    pages: Res<UiPages>,
    selection: Res<HeroSelection>,
    mut heroes: Query<(EntityId, &Hero, &mut HeroGreeting)>,
    mut montages: Sender<AnimationMontageRequest>,
) {
    let all = heroes.iter().map(|(entity, hero, _)| (entity, hero));
    let chosen = find_hero_at(selection.hero, all);
    for (entity, _, greeting) in &mut heroes {
        let is_on_stage = pages.shows(PAGE) && chosen == Some(entity);
        if is_on_stage && !greeting.on_stage {
            montages.send(AnimationMontageRequest {
                target: entities.make_ref(entity),
                montage: Some(greeting.state_name),
                slot: MontageSlot::FullBody,
            });
        }
        greeting.on_stage = is_on_stage;
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<HeroCamera>();
    types.component::<HeroFace>();
    types.component::<HeroGreeting>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, act_hero)
        .after(step_camera_rigs)
        .after(use_hero_buttons)
        .after(film_bench);
    systems.add(SystemStage::Gameplay, greet_hero);
    systems
        .add(SystemStage::Gameplay, film_hero)
        .after(act_hero);
}
