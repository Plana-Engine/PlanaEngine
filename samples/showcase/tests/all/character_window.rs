//! The character window of the UI level.

use plana_anim::components::Expression;
use plana_anim::runtime::AnimatorRuntime;
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;
use showcase::ui_showcase::hero::Hero;
use showcase::ui_showcase::hero_view_3d::HeroGreeting;
use showcase::ui_showcase::hero_view_model::HeroSelection;
use showcase::ui_showcase::hero_view_model::{
    HeroGearViewModel, HeroGearsViewModel, HeroLevelViewModel, HeroLineViewModel,
    HeroSkillsViewModel, HeroTabsViewModel,
};

use crate::Level;

#[test]
fn a_hero_levels_up_while_the_materials_last() {
    let mut level = Level::start("ui");
    let shown = level.view::<HeroLevelViewModel>();
    assert_eq!(shown.level, 63);
    assert!(level.view::<HeroTabsViewModel>().shows_stats);
    for _ in 0..20 {
        level.press("hero.level_up");
    }
    level.ticks(300);
    let shown = level.view::<HeroLevelViewModel>();
    assert_eq!(shown.materials, 2);
    assert!(shown.refused);
    assert_eq!((shown.level_ups, shown.level), (4, 67));
}

#[test]
fn two_heroes_trade_gear_when_one_takes_what_the_other_holds() {
    let mut level = Level::start("ui");
    let shown = level.view::<HeroGearsViewModel>();
    assert_eq!(shown.gears.len(), 4);
    assert!(level.view::<HeroGearViewModel>().equipped);
    let mora = shown.gears[0].holder.clone();
    let lumen = shown.gears[1].holder.clone();
    level.press_item("hero.select_gear", 1);
    assert!(level.view::<HeroGearViewModel>().taken_from_other);
    level.press("hero.equip_gear");
    let shown = level.view::<HeroGearsViewModel>();
    assert!(level.view::<HeroGearViewModel>().equipped);
    assert_eq!(shown.gears[1].holder, mora);
    assert_eq!(shown.gears[0].holder, lumen);
    level.press_item("hero.select_gear", 3);
    level.press("hero.equip_gear");
    let shown = level.view::<HeroGearsViewModel>();
    assert_eq!(shown.gears[3].holder, mora);
    assert!(!shown.gears[1].held);
}

#[test]
fn a_skill_opens_after_the_one_before_it_is_learned() {
    let mut level = Level::start("ui");
    let shown = level.view::<HeroSkillsViewModel>();
    assert_eq!((shown.skills.len(), shown.links.len()), (8, 7));
    let points = shown.points;
    level.press_item("hero.select_skill", 6);
    assert!(!level.view::<HeroSkillsViewModel>().skills[6].open);
    level.press("hero.learn_skill");
    assert_eq!(level.view::<HeroSkillsViewModel>().points, points);
    level.press_item("hero.select_skill", 4);
    level.press("hero.learn_skill");
    let shown = level.view::<HeroSkillsViewModel>();
    assert_eq!(shown.points, points - 1);
    assert!(shown.skills[4].known);
    assert!(shown.skills[6].open);
}

#[test]
fn a_voice_line_is_read_out_and_changes_the_face() {
    let mut level = Level::start("ui");
    level.open_page("character");
    level.press_item("hero.select_tab", 3);
    level.press_item("hero.play_line", 2);
    assert!(level.view::<HeroLineViewModel>().shown_ratio < 0.5);
    level.ticks(240);
    assert!(level.view::<HeroLineViewModel>().shown_ratio >= 1.0);
    let heroes = level.world.query::<(&Hero, &Expression)>();
    let mut heroes = heroes.iter();
    let on_stage = heroes.find(|(hero, _)| hero.order == level.shown::<HeroSelection>().hero);
    let (hero, face) = on_stage.expect("a hero is shown");
    let line = &hero.lines[2];
    assert!(line.relaxed > 0.0);
    assert!((face.relaxed_weight - line.relaxed).abs() < 0.02);
    assert!((face.happy_weight - line.happy).abs() < 0.02);
}

#[test]
fn a_hero_greets_once_when_it_steps_into_view() {
    let greets = |level: &Level, order: u32| {
        let heroes = level.world.query::<(&Hero, &AnimatorRuntime)>();
        let mut heroes = heroes.iter();
        let hero = heroes.find(|(hero, _)| hero.order == order);
        let (_, animator) = hero.expect("the hero is animated");
        animator.active_custom_state_name == Some(StringId::new("Greeting"))
    };
    let mut level = Level::start("ui");
    assert!(!greets(&level, 0));
    level.open_page("character");
    level.ticks(10);
    assert!(greets(&level, 0));
    assert!(!greets(&level, 1));
    level.press_item("hero.select_hero", 1);
    level.ticks(10);
    assert!(greets(&level, 1));
    level.ticks(300);
    assert!(!greets(&level, 1));
}

#[test]
fn the_chosen_hero_steps_on_the_stage_when_the_orders_have_gaps() {
    let mut level = Level::start("ui");
    let heroes = level.world.query::<(EntityId, &Hero)>();
    let heroes: Vec<EntityId> = heroes.iter().map(|(entity, _)| entity).collect();
    for hero in heroes {
        level.world.get_mut::<Hero>(hero).unwrap().order *= 5;
    }
    level.open_page("character");
    level.press_item("hero.select_hero", 1);
    level.ticks(10);
    let heroes = level.world.query::<(&Hero, &HeroGreeting)>();
    let on_stage = heroes.iter().filter(|(_, greeting)| greeting.on_stage);
    let orders: Vec<u32> = on_stage.map(|(hero, _)| hero.order).collect();
    assert_eq!(orders, [5]);
}
