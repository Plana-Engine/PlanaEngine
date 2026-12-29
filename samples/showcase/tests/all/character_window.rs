//! The character window of the UI level.

use plana_anim::components::Expression;
use plana_anim::runtime::AnimatorRuntime;
use plana_core::string_id::StringId;
use showcase::ui_showcase::roster::Hero;
use showcase::ui_showcase::roster::shown::Roster;

use crate::Level;

#[test]
fn a_hero_levels_up_while_the_materials_last() {
    let mut level = Level::start("ui");
    let roster = level.shown::<Roster>();
    assert_eq!(roster.level, 63);
    assert!(roster.shows_stats);
    for _ in 0..20 {
        level.press("ui_showcase.level_hero_up");
    }
    level.ticks(300);
    let roster = level.shown::<Roster>();
    assert_eq!(roster.materials, 2);
    assert!(roster.level_up_refused);
    assert_eq!((roster.level_ups, roster.level), (4, 67));
}

#[test]
fn two_heroes_trade_gear_when_one_takes_what_the_other_holds() {
    let mut level = Level::start("ui");
    let roster = level.shown::<Roster>();
    assert_eq!(roster.gears.len(), 4);
    assert!(roster.gear_equipped);
    let mora = roster.gears[0].holder.clone();
    let lumen = roster.gears[1].holder.clone();
    level.press_item("ui_showcase.select_hero_gear", 1);
    assert!(level.shown::<Roster>().gear_taken_from_other);
    level.press("ui_showcase.equip_hero_gear");
    let roster = level.shown::<Roster>();
    assert!(roster.gear_equipped);
    assert_eq!(roster.gears[1].holder, mora);
    assert_eq!(roster.gears[0].holder, lumen);
    level.press_item("ui_showcase.select_hero_gear", 3);
    level.press("ui_showcase.equip_hero_gear");
    let roster = level.shown::<Roster>();
    assert_eq!(roster.gears[3].holder, mora);
    assert!(!roster.gears[1].held);
}

#[test]
fn a_skill_opens_after_the_one_before_it_is_learned() {
    let mut level = Level::start("ui");
    let roster = level.shown::<Roster>();
    assert_eq!((roster.skills.len(), roster.links.len()), (8, 7));
    let points = roster.skill_points;
    level.press_item("ui_showcase.select_hero_skill", 6);
    assert!(!level.shown::<Roster>().skills[6].open);
    level.press("ui_showcase.learn_hero_skill");
    assert_eq!(level.shown::<Roster>().skill_points, points);
    level.press_item("ui_showcase.select_hero_skill", 4);
    level.press("ui_showcase.learn_hero_skill");
    let roster = level.shown::<Roster>();
    assert_eq!(roster.skill_points, points - 1);
    assert!(roster.skills[4].known);
    assert!(roster.skills[6].open);
}

#[test]
fn a_voice_line_is_read_out_and_changes_the_face() {
    let mut level = Level::start("ui");
    level.open_page("character");
    level.press_item("ui_showcase.select_hero_tab", 3);
    level.press_item("ui_showcase.play_hero_line", 2);
    assert!(level.shown::<Roster>().line_ratio < 0.5);
    level.ticks(240);
    let roster = level.shown::<Roster>();
    assert!(roster.line_ratio >= 1.0);
    let heroes = level.world.query::<(&Hero, &Expression)>();
    let mut heroes = heroes.iter();
    let on_stage = heroes.find(|(hero, _)| hero.order == roster.hero);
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
    level.press_item("ui_showcase.select_hero", 1);
    level.ticks(10);
    assert!(greets(&level, 1));
    level.ticks(300);
    assert!(!greets(&level, 1));
}
