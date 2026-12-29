use plana_playtest::system_order::{check_game_order, check_order_does_not_matter};
use template_3d::Template3d;

#[test]
fn the_order_of_the_systems_is_the_reviewed_one() {
    let reviewed = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/system_order.txt");
    check_game_order(Box::new(Template3d), reviewed);
}

#[test]
fn a_shuffled_order_ends_in_the_same_state() {
    check_order_does_not_matter(|| Box::new(Template3d), |play| play.ticks(1));
}
