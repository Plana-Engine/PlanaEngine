use plana_core::input::KeyCode;
use plana_editor::play::PlayState;

use crate::yard::{POST, Yard};

#[test]
fn the_play_options_choose_how_many_play_and_over_which_line() {
    let mut yard = Yard::new();
    yard.run_by_name("worse network (100 ms");
    let line = yard.commands.runtime().line_conditions();
    assert_eq!((line.latency_sec, line.loss_rate), (0.05, 0.05));
    yard.run_by_name("network as it is");
    let line = yard.commands.runtime().line_conditions();
    assert_eq!((line.latency_sec, line.loss_rate), (0.0, 0.0));

    yard.run_by_name("2 players");
    assert_eq!(yard.commands.people_of_play(), 2);
    yard.move_to(POST, 1.0);
    yard.press(KeyCode::F8, &[]);
    assert_eq!(yard.play_state(), PlayState::Editing);
    assert!(
        yard.status().contains("Save the scene first"),
        "{}",
        yard.status()
    );
    yard.run_by_name("1 player");
    yard.press(KeyCode::F8, &[]);
    yard.step(1);
    assert_eq!(yard.play_state(), PlayState::Playing);

    yard.press(KeyCode::F1, &[KeyCode::LeftShift]);
    yard.run_by_name("worse network (50 ms");
    assert_eq!(yard.play_state(), PlayState::Playing);
    let line = yard.commands.runtime().line_conditions();
    assert_eq!((line.latency_sec, line.loss_rate), (0.025, 0.01));
}
