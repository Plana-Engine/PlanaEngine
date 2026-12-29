use plana_core::math::Vec4;
use plana_ui::UiFrame;
use plana_ui::components::{Node, Panel, UiFlexDirection};
use plana_ui::resources::{UiSafeArea, UiScale, UiTime};
use plana_ui::values::UiLength;
use plana_world::components::ChildOf;
use plana_world::world::World;

use crate::support::{TestUi, assert_near, frame};

const COLUMN: &str = r#"{"Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}"#;
const BOX: &str = r#"{"Node": {"height": "100px"}}"#;

#[test]
fn a_padded_column_gives_a_growing_child_what_a_fixed_one_leaves() {
    let mut test = TestUi::new();
    let root = test.spawn(
        r#"{"Node": {"width": "100%", "height": "100%", "flex_direction": "Column", "padding.left": "10px",
            "padding.right": "10px", "padding.top": "10px", "padding.bottom": "10px"}}"#,
    );
    let top = test.spawn_in(root, r#"{"Node": {"height": "200px"}}"#);
    let rest = test.spawn_in(root, r#"{"Node": {"flex_grow_factor": 1}}"#);
    test.update();
    assert_eq!(test.area(root), [0.0, 0.0, 1920.0, 1080.0]);
    assert_eq!(test.area(top), [10.0, 10.0, 1900.0, 200.0]);
    assert_eq!(test.area(rest), [10.0, 210.0, 1900.0, 860.0]);
    assert_eq!(test.placed(root).padding_pixels, Vec4::splat(10.0));

    test.update_at(960, 540);
    assert_eq!(test.area(top), [5.0, 5.0, 950.0, 100.0]);
    assert_eq!(test.area(rest), [5.0, 105.0, 950.0, 430.0]);
}

#[test]
fn a_row_takes_percentages_gaps_and_an_absolute_child() {
    let mut test = TestUi::new();
    let root = test.spawn(r#"{"Node": {"width": "100%", "height": "100%", "column_gap": "20px"}}"#);
    let left = test.spawn_in(root, r#"{"Node": {"width": "25%"}}"#);
    let right = test.spawn_in(root, r#"{"Node": {"flex_grow_factor": 1}}"#);
    let floating = test.spawn_in(
        right,
        r#"{"Node": {"position_type": "Absolute", "left": "100px", "top": "50px", "width": "10px", "height": "10px"}}"#,
    );
    test.update();
    assert_eq!(test.area(left), [0.0, 0.0, 480.0, 1080.0]);
    assert_eq!(test.area(right), [500.0, 0.0, 1420.0, 1080.0]);
    assert_eq!(test.area(floating), [600.0, 50.0, 10.0, 10.0]);
}

#[test]
fn a_box_around_the_corner_of_the_display_keeps_its_size() {
    let mut test = TestUi::new();
    let sign = test.spawn(
        r#"{"Node": {"position_type": "Absolute", "left": "-18.5px", "top": "0px", "width": "37px", "height": "9px"}}"#,
    );
    test.update();
    assert_eq!(test.area(sign), [-18.0, 0.0, 37.0, 9.0]);
}

#[test]
fn the_reference_resolution_fits_into_any_display_and_the_user_scales_it_further() {
    let mut test = TestUi::new();
    let square = test.spawn(r#"{"Node": {"width": "100px", "height": "100px"}}"#);
    for (width, height, factor) in [
        (1920, 1080, 1.0),
        (2560, 1080, 1.0),
        (1440, 1080, 0.75),
        (1080, 1920, 0.5625),
    ] {
        test.update_at(width, height);
        assert_near(test.world().resource::<UiScale>().unwrap().factor, factor);
        assert_eq!(
            test.placed(square).size_pixels.x,
            (100.0 * factor).round(),
            "{width} x {height}"
        );
    }
    test.world().resource_mut::<UiScale>().unwrap().user_scale = 2.0;
    test.update();
    assert_eq!(test.placed(square).size_pixels.x, 200.0);
}

#[test]
fn roots_sit_inside_the_safe_area() {
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    test.update_with(&UiFrame {
        safe_area: UiSafeArea {
            left_pixels: 40.0,
            top_pixels: 30.0,
            right_pixels: 20.0,
            bottom_pixels: 10.0,
        },
        ..frame()
    });
    assert_eq!(test.area(root), [40.0, 30.0, 1860.0, 1040.0]);
}

#[test]
fn shown_nodes_with_a_color_are_drawn_in_the_order_of_their_z_index() {
    let mut test = TestUi::with_styles(
        r#"{"palette": {"red": [1, 0, 0, 1], "blue": [0, 0, 1, 1], "green": [0, 1, 0, 0.5]},
            "panel_styles": {"red_blue": {"background_color": "red", "border_color": "blue"},
                            "green": {"background_color": "green"}}}"#,
    );
    let root = test.spawn(COLUMN);
    let node =
        r#""Node": {"height": "100px", "border_pixels": 4, "border_radius_pixels": [8, 8, 8, 8]}"#;
    let upper = test.spawn_in(
        root,
        &format!(r#"{{{node}, "Panel": {{"style": "red_blue"}}, "ZIndex": {{"value": 1}}}}"#),
    );
    let lower = test.spawn_in(
        root,
        &format!(r#"{{{node}, "Panel": {{"style": "green"}}}}"#),
    );
    test.update();
    assert_eq!(test.commands().len(), 2);
    assert_eq!(test.ui.draw_list().display_width, 1920);
    assert_eq!(test.color(0), 0x8000_FF00);
    let drawn = test.rect(1);
    assert_eq!([drawn.min.x, drawn.min.y], [0.0, 0.0]);
    assert_eq!([drawn.size.x, drawn.size.y], [1920.0, 100.0]);
    assert_eq!(drawn.border_width, 4.0);
    assert_eq!(drawn.border_color, 0xFFFF_0000);
    assert_eq!(drawn.corner_radii, Vec4::splat(8.0));
    assert_eq!(test.color(1), 0xFF00_00FF);
    let order = [root, lower, upper].map(|node| test.placed(node).stack_index);
    assert_eq!(order, [0, 1, 2]);

    test.set(upper, r#"{"Visibility": {"value": "Hidden"}}"#);
    test.update();
    assert_eq!(test.commands().len(), 1);
    assert!(!test.placed(upper).shown);
    assert_eq!(test.placed(lower).position_pixels.y, 100.0);

    test.set(upper, r#"{"Node": {"display": "None"}}"#);
    test.update();
    assert_eq!(test.placed(lower).position_pixels.y, 0.0);
}

#[test]
fn a_visible_child_of_a_hidden_parent_is_drawn_but_not_one_of_an_undisplayed_parent() {
    let mut test = TestUi::with_styles(
        r#"{"palette": {"white": [1, 1, 1, 1]}, "panel_styles": {"white": {"background_color": "white"}}}"#,
    );
    let root = test.spawn(COLUMN);
    let parent = test.spawn_in(
        root,
        r#"{"Node": {"height": "50px"}, "Visibility": {"value": "Hidden"}}"#,
    );
    let white = r#"{"Node": {"height": "50px"}, "Panel": {"style": "white"}}"#;
    let inherits = test.spawn_in(parent, white);
    let shows = test.spawn_in(parent, white);
    test.set(shows, r#"{"Visibility": {"value": "Visible"}}"#);
    test.update();
    assert!(!test.placed(parent).shown);
    assert!(!test.placed(inherits).shown);
    assert!(test.placed(shows).shown);
    assert_eq!(test.commands().len(), 1);

    test.set(parent, r#"{"Node": {"display": "None"}}"#);
    test.update();
    assert!(!test.placed(shows).shown);
    assert_eq!(test.commands(), []);
}

#[test]
fn the_draw_order_of_siblings_follows_z_index_edits_and_never_changes_the_layout() {
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    let first = test.spawn_in(root, BOX);
    let second = test.spawn_in(root, BOX);
    test.set(first, r#"{"ZIndex": {"value": 1}}"#);
    test.update();
    assert!(test.placed(first).stack_index > test.placed(second).stack_index);

    test.set(first, r#"{"ZIndex": {"value": 0}}"#);
    test.update();
    assert!(test.placed(first).stack_index < test.placed(second).stack_index);
    assert_eq!(test.placed(first).position_pixels.y, 0.0);
    assert_eq!(test.placed(second).position_pixels.y, 100.0);
}

#[test]
fn a_node_that_hides_or_loses_its_only_child_forgets_an_absolute_one() {
    const FLOATING: &str = r#"{"Node": {"position_type": "Absolute", "width": "10px"}}"#;
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    for hides in [false, true] {
        let holder = test.spawn_in(root, BOX);
        let floating = test.spawn_in(holder, FLOATING);
        test.update();
        assert_eq!(test.area(floating)[2], 10.0);
        if hides {
            test.set(holder, r#"{"Node": {"display": "None"}}"#);
            test.update();
        }
        test.world().despawn(floating);
        test.update();
        test.update_at(960, 540);
    }
}

#[test]
fn layout_follows_despawns_and_new_parents() {
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    let first = test.spawn_in(root, BOX);
    let second = test.spawn_in(root, BOX);
    let panel = test.spawn_in(
        root,
        r#"{"Node": {"position_type": "Absolute", "left": "500px", "top": "500px", "width": "300px",
            "height": "100px", "flex_direction": "Column"}}"#,
    );
    test.update();
    assert_eq!(test.placed(second).position_pixels.y, 100.0);
    assert_eq!(test.ui.inspect()["layout_nodes"].as_u64(), Some(4));

    test.world().despawn(first);
    test.update();
    assert_eq!(test.placed(second).position_pixels.y, 0.0);
    assert_eq!(test.ui.inspect()["layout_nodes"].as_u64(), Some(3));

    test.move_into(second, panel);
    test.update();
    assert_eq!(test.area(second), [500.0, 500.0, 300.0, 100.0]);

    test.world().remove::<ChildOf>(second);
    test.update();
    assert_eq!(test.area(second)[..2], [0.0, 0.0]);

    test.world().despawn(root);
    test.update();
    assert_eq!(test.ui.inspect()["layout_nodes"].as_u64(), Some(1));
}

#[test]
fn a_page_that_is_not_displayed_can_lose_what_stood_absolutely_in_it() {
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    let page = test.spawn_in(root, BOX);
    let badge = test.spawn_in(
        page,
        r#"{"Node": {"position_type": "Absolute", "width": "10px", "height": "10px"}}"#,
    );
    test.update();
    test.set(page, r#"{"Node": {"display": "None"}}"#);
    test.update();
    assert_eq!(test.area(badge)[2..], [0.0, 0.0]);
    test.world().despawn(badge);
    test.update();
    test.set(page, r#"{"Node": {"display": "Flex"}}"#);
    test.update();
    assert_eq!(test.area(page), [0.0, 0.0, 1920.0, 100.0]);
}

#[test]
fn components_of_the_ui_need_a_node() {
    let mut test = TestUi::new();
    let loose = test.world().spawn("");
    test.world().insert(loose, Panel::default());
    assert!(test.world().recheck_rules().is_err());
    test.world().insert(loose, Node::default());
    assert!(test.world().recheck_rules().is_ok());
}

#[test]
fn worlds_share_nothing() {
    let mut test = TestUi::new();
    let game = World::default();
    assert!(test.world().pool_by_name("Node").is_some());
    assert!(game.pool_by_name("Node").is_none());

    let mut other = TestUi::new();
    let square = r#"{"Node": {"width": "100px", "height": "100px"}}"#;
    let mine = test.spawn(square);
    let theirs = other.spawn(square);
    test.update();
    other.update_at(960, 540);
    assert_eq!(test.placed(mine).size_pixels.x, 100.0);
    assert_eq!(other.placed(theirs).size_pixels.x, 50.0);
}

#[test]
fn the_clock_advances_every_frame_and_inspect_reports_the_ui() {
    let mut test = TestUi::new();
    test.update();
    test.update();
    let time = test.world().resource::<UiTime>().unwrap();
    assert_eq!(time.frame, 2);
    assert!((time.elapsed_sec - 2.0 / 60.0).abs() < 1e-9);
    let report = test.ui.inspect();
    assert_eq!(report["frame"].as_u64(), Some(2));
    assert_eq!(report["scale_factor"].as_f64(), Some(1.0));
    assert!(report["systems"].is_object());
}

#[test]
fn a_node_changed_by_code_is_laid_out_again() {
    let mut test = TestUi::new();
    let root = test.spawn(COLUMN);
    let child = test.spawn_in(root, BOX);
    test.update();
    let node = test.world().get_mut::<Node>(root).unwrap();
    node.flex_direction = UiFlexDirection::Row;
    node.padding.left = UiLength::Px(7.0);
    test.update();
    assert_eq!(test.area(child)[..2], [7.0, 0.0]);
}

#[test]
fn a_root_stands_at_the_right_and_bottom_edge_that_it_names() {
    let mut test = TestUi::new();
    let root = test.spawn(
        r#"{"Node": {"position_type": "Absolute", "right": "20px", "bottom": "20px",
                    "width": "300px", "height": "100px"}}"#,
    );
    test.update();
    assert_eq!(test.area(root), [1600.0, 960.0, 300.0, 100.0]);
}
