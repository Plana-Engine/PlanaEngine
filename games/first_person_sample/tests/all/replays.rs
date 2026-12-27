use first_person_sample::FirstPersonSample;
use plana_playtest::replays::assert_replays_are_equal_at_every_frame_rate;

#[test]
fn a_replay_is_the_same_at_every_frame_rate() {
    assert_replays_are_equal_at_every_frame_rate(|| Box::new(FirstPersonSample), None);
}
