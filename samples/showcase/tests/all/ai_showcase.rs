use plana_ai::behavior::BehaviorRuntime;
use plana_ai::perception::NoiseRequest;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::components::Transform;
use showcase::ai_showcase::chaser::{Chaser, ChaserState};
use showcase::ai_showcase::hiding::HidingSpot;
use showcase::play::PlayState;

use crate::on_foot::{OnFoot, SEC, on_floor};

/// Behind the bricks beside the window, where the chaser does not see.
const IN_BOOTH: WorldPosition = WorldPosition::new(2.6, 0.0, 6.7);
const IN_WARDROBE: WorldPosition = WorldPosition::new(3.65, 0.0, -4.5);
const WARDROBE_DOOR: &str = "WardrobeDoor";
const WARDROBE_FRONT: WorldPosition = WorldPosition::new(4.1, 1.1, -4.5);
const GATE: WorldPosition = WorldPosition::new(5.8, 0.8, 0.35);

#[test]
fn it_patrols_chases_what_it_sees_searches_where_it_lost_it_and_patrols_again() {
    let mut play = OnFoot::start("ai");
    play.move_character(IN_BOOTH);
    play.ticks(3 * SEC);
    assert_eq!(play.chaser_state(), ChaserState::Patrol);
    let on_patrol = play.get::<Transform>(play.named("Chaser")).clone();
    let ahead = on_patrol.position.translated(on_patrol.forward() * 3.0);

    play.move_character(on_floor(ahead.x, ahead.z));
    play.until_chaser_is_in(ChaserState::Chase, 5);
    play.move_character(IN_BOOTH);
    play.ticks(2 + 7 * SEC);
    assert_eq!(play.chaser_state(), ChaserState::Chase);
    play.until_chaser_is_in(ChaserState::Search, 90);
    play.ticks(14 * SEC);
    assert_eq!(play.chaser_state(), ChaserState::Search);
    play.until_chaser_is_in(ChaserState::Patrol, 90);
    assert!(play.is_in(PlayState::Playing));
}

/// How many ticks the chaser is in the gap that the gate can close, and in the other, in two rounds of its patrol.
fn count_ticks_in_gaps(play: &mut OnFoot) -> (u32, u32) {
    let (mut east, mut west) = (0, 0);
    for _ in 0..60 * SEC {
        play.ticks(1);
        let at = play.chaser_place();
        assert_eq!(play.chaser_state(), ChaserState::Patrol);
        if at.z.abs() < 0.3 {
            east += u32::from(at.x > 0.0);
            west += u32::from(at.x < 0.0);
        }
    }
    (east, west)
}

#[test]
fn it_goes_the_other_way_round_while_the_gate_is_shut() {
    let mut play = OnFoot::start("ai");
    play.move_character(IN_BOOTH);
    let (east, west) = count_ticks_in_gaps(&mut play);
    assert!(east > 0 && west > 0, "{east}, {west}");

    for _ in 0..60 * SEC {
        if play.chaser_place().x > -3.0 || play.chaser_place().z > -1.0 {
            play.ticks(1);
        }
    }
    play.use_from((5.7, 1.5), "Gate", GATE);
    play.move_character(IN_BOOTH);
    // It can have seen who shut the gate.
    play.until_chaser_is_in(ChaserState::Patrol, 60 * SEC);
    let (east, west) = count_ticks_in_gaps(&mut play);
    assert!(east == 0 && west > 0, "{east}, {west}");
}

#[test]
fn it_opens_the_wardrobe_in_which_it_saw_the_player_hide() {
    let mut play = OnFoot::start("ai");
    play.use_from((5.2, -4.5), WARDROBE_DOOR, WARDROBE_FRONT);
    assert!(play.door(WARDROBE_DOOR).open);
    play.move_character(IN_WARDROBE);
    let chaser = play.named("Chaser");
    let toward_wardrobe = Quat::from_axis_angle(Vec3::Y, std::f32::consts::FRAC_PI_2);
    play.teleport(chaser, on_floor(6.5, -4.5), toward_wardrobe);
    let spot = play.named("WardrobeInside");
    let remembers = |play: &OnFoot| {
        let seen_by = play.get::<HidingSpot>(spot).seen_inside_by;
        play.world.entities().resolve(&seen_by) == Some(play.chaser_mind())
    };
    for _ in 0..10 {
        if !remembers(&play) {
            play.ticks(1);
        }
    }
    assert!(remembers(&play));
    assert_eq!(play.chaser_state(), ChaserState::Chase);

    let shut = |play: &mut OnFoot| {
        play.look_at(WorldPosition::new(4.7, 1.1, -5.0));
        play.tap_interact();
        assert!(!play.door(WARDROBE_DOOR).open);
    };
    shut(&mut play);
    let mut reopened = false;
    for _ in 0..20 * SEC {
        play.ticks(1);
        reopened |= play.door(WARDROBE_DOOR).open;
        if play.is_in(PlayState::Caught) {
            assert!(reopened, "caught through the shut door");
            return;
        }
    }
    panic!("the chaser stands at {:?}", play.chaser_place());
}

#[test]
fn it_searches_right_outside_the_wardrobe_when_it_did_not_see_the_player_hide() {
    let mut play = OnFoot::start("ai");
    play.move_character(IN_WARDROBE);
    let chaser = play.named("Chaser");
    play.teleport(chaser, on_floor(6.0, -4.5), Quat::IDENTITY);
    play.world.send_request(NoiseRequest {
        position: WorldPosition::new(4.2, 1.0, -4.5),
        range_m: 6.0,
        ..NoiseRequest::default()
    });
    play.until_chaser_is_in(ChaserState::Search, 5);
    let mut nearest_m = f64::MAX;
    for _ in 0..16 * SEC {
        if play.chaser_state() != ChaserState::Search {
            break;
        }
        play.ticks(1);
        nearest_m = nearest_m.min(play.chaser_place().distance_to(IN_WARDROBE));
        assert!(!play.door(WARDROBE_DOOR).open && play.is_in(PlayState::Playing));
    }
    assert!(nearest_m < 2.0, "{nearest_m}");
    assert_eq!(play.chaser_state(), ChaserState::Patrol);
}

#[test]
fn a_catch_starts_the_level_again() {
    let mut play = OnFoot::start("ai");
    let start = play.position(play.character());
    play.stand_before_chaser();
    play.ticks(1);
    assert_eq!(play.open_screens(), ["game://ui/play/caught.ui.json"]);
    assert_eq!(play.shown_text("caught_heading"), "잡혔습니다");
    play.ticks(150);
    assert!(play.is_in(PlayState::Playing));
    assert!(play.position(play.character()).distance_to(start) < 0.1);
}

type ChaserFrame = (
    WorldPosition,
    Quat,
    Option<StringId>,
    f32,
    f32,
    WorldPosition,
);

fn record_chaser() -> Vec<ChaserFrame> {
    let mut play = OnFoot::start("ai");
    let mut frames = Vec::new();
    for tick in 0..1000 {
        match tick {
            0 | 330 => play.move_character(IN_BOOTH),
            300 => {
                let chaser = play.get::<Transform>(play.named("Chaser"));
                let ahead = chaser.position.translated(chaser.forward() * 3.0);
                play.move_character(on_floor(ahead.x, ahead.z));
            }
            _ => {}
        }
        play.ticks(1);
        let place = play.get::<Transform>(play.named("Chaser"));
        let mind = play.chaser_mind();
        let behavior = play.get::<BehaviorRuntime>(mind);
        let last_known = play.get::<Chaser>(mind).last_known_position;
        frames.push((
            place.position,
            place.rotation,
            behavior.state,
            behavior.state_sec,
            behavior.since_seen_sec,
            last_known,
        ));
    }
    frames
}

#[test]
fn it_repeats_1000_ticks_exactly_on_any_number_of_threads() {
    let first = record_chaser();
    for state in ["patrol", "chase", "search"] {
        assert!(
            first.iter().any(|frame| frame.2 == StringId::named(state)),
            "{state}"
        );
    }
    for threads in [4, 1] {
        let pool = rayon::ThreadPoolBuilder::new().num_threads(threads).build();
        let again = pool.unwrap().install(record_chaser);
        let differing = first.iter().zip(&again).position(|(a, b)| a != b);
        assert_eq!(differing, None, "{threads} threads");
    }
}
