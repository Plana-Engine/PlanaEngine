use horror_sample::HorrorSample;
use horror_sample::flow::HorrorState;
use plana_gameplay::game_state::GameStateChangeRequest;
use plana_playtest::Playtest;
use plana_playtest::system_order::{check_game_order, check_order_does_not_matter};

#[test]
fn the_order_of_the_systems_is_the_reviewed_one() {
    let reviewed = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/system_order.txt");
    check_game_order(Box::new(HorrorSample), reviewed);
}

fn start_round(play: &mut Playtest) {
    play.ticks(1);
    play.world
        .send_request(GameStateChangeRequest::to(HorrorState::Playing));
    play.ticks(2);
}

#[test]
fn a_shuffled_order_ends_in_the_same_state() {
    check_order_does_not_matter(|| Box::new(HorrorSample), start_round);
}
