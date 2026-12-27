use plana_core::math::Vec2;
use plana_platform::input::KeyCode;

use crate::yard::Yard;

const SLOWEST_BUTTON: &str = "report_button";

#[test]
fn a_bar_of_the_graph_picks_the_frame_to_break_down() {
    let mut yard = Yard::new();
    yard.step(4);
    yard.click("tab_profiler");
    yard.step(1);
    assert!(!yard.shows(SLOWEST_BUTTON));

    let graph = yard.node("frame_graph");
    yard.click_at(
        graph.min_pixels + Vec2::new(3.0, graph.size_pixels.y * 0.5),
        &[],
    );
    yard.step(1);
    assert!(yard.shows(SLOWEST_BUTTON));
    yard.click("tab_output_log");
    assert!(!yard.shows("frame_graph"));
    yard.click("tab_profiler");
    yard.step(1);
    yard.click(SLOWEST_BUTTON);
    yard.step(1);
    assert!(!yard.shows(SLOWEST_BUTTON));
}

#[test]
fn the_graph_shows_as_many_frames_as_fit_and_keeps_the_picked_one() {
    let mut yard = Yard::new();
    // More than fit, and nearly all that are kept.
    yard.step(580);
    yard.click("tab_profiler");
    yard.step(1);
    let graph = yard.node("frame_graph");
    assert!(graph.size_pixels.x > 200.0);
    assert!(yard.node("bar").size_pixels.x >= 3.0);

    yard.click_at(
        graph.min_pixels + Vec2::new(2.0, graph.size_pixels.y * 0.5),
        &[],
    );
    // Meanwhile the frames of that time are forgotten.
    yard.step(600);
    assert!(yard.shows(SLOWEST_BUTTON));

    let grip = yard.middle_of("split_right");
    let farther = grip + Vec2::new(120.0, 0.0);
    yard.point(grip, true, true, &[]);
    yard.point(farther, true, false, &[]);
    yard.point(farther, false, true, &[]);
    yard.step(1);
    let wider = yard.node("frame_graph").size_pixels.x;
    assert!((wider - graph.size_pixels.x - 120.0).abs() < 1.0);
    assert!(yard.node("bar").size_pixels.x >= 3.0);
    yard.press(KeyCode::Escape, &[]);
    yard.click(SLOWEST_BUTTON);
    yard.step(1);
    assert!(!yard.shows(SLOWEST_BUTTON));
}
