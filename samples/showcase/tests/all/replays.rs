use plana_playtest::replays::assert_replays_are_equal_at_every_frame_rate;
use showcase::Showcase;

use super::cook_what_the_levels_need;

fn check(level: &str) {
    cook_what_the_levels_need();
    let scene = format!("game://scenes/{level}.scene.json");
    assert_replays_are_equal_at_every_frame_rate(|| Box::new(Showcase), Some(&scene));
}

#[test]
fn a_replay_of_the_toon_characters_is_the_same_at_every_frame_rate() {
    check("toon");
}

#[test]
fn a_replay_of_the_water_is_the_same_at_every_frame_rate() {
    check("water");
}

#[test]
fn a_replay_of_the_weather_is_the_same_at_every_frame_rate() {
    check("weather");
}

#[test]
fn a_replay_of_the_escape_is_the_same_at_every_frame_rate() {
    check("escape");
}

#[test]
fn a_replay_of_the_destruction_is_the_same_at_every_frame_rate() {
    check("destruction");
}
