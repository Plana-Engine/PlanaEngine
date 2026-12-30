//! How a hero acts while the character window is open: it shows the mood of its voice line, turns as asked and greets.

use plana_anim::components::{AnimationMontageRequest, Expression, MontageSlot};
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Quat, Vec3, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::Transform;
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
use super::workbench_stage::film_bench;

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

/// The voice line that the chosen hero reads now.
fn line_of<'a>(hero: &'a Hero, selection: &HeroSelection) -> Option<&'a HeroLine> {
    let line = hero.lines.get(selection.line as usize);
    line.filter(|_| selection.tab == HeroTab::Record)
}

pub(super) fn act_hero(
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
}
