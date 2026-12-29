use std::collections::BTreeMap;
use std::fs;

use plana_core::input::PointerShape;
use plana_core::math::Vec2;
use plana_editor::layout::Layout;
use plana_platform::platform::WindowPlacement;

use crate::yard::Yard;

#[test]
fn the_layout_file_keeps_everything_and_a_broken_one_starts_afresh() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("editor_layout.json");
    assert_eq!(Layout::read(&file), Layout::default());

    let mut layout = Layout {
        bottom_panel_shown: false,
        engine_content_shown: true,
        window: Some(WindowPlacement {
            x: -40,
            y: 20,
            width: 1200,
            height: 800,
            maximized: true,
        }),
        ..Layout::default()
    };
    layout.panel_sizes.insert("right".into(), 512.5);
    layout
        .selected_tabs
        .insert("tools".into(), "output_log".into());
    layout.flipped_sections.insert("Transform".into());
    let [first, second] = ["game://scenes/a.scene.json", "game://scenes/b.scene.json"];
    for scene in [first, second, first] {
        layout.add_recent_scene("pong", scene);
    }
    assert_eq!(layout.recent_scenes["pong"], [first, second]);
    layout.write(&file).unwrap();
    assert_eq!(Layout::read(&file), layout);

    fs::write(&file, "{ broken").unwrap();
    assert_eq!(Layout::read(&file), Layout::default());
}

#[test]
fn the_editor_opens_again_with_the_panel_sizes_and_tabs_it_closed_with() {
    let mut yard = Yard::new();
    let width = |yard: &Yard| yard.node("right").size_pixels.x;
    let before = width(&yard);
    let splitter = yard.middle_of("split_right");
    yard.drag(splitter, splitter - Vec2::new(90.0, 0.0));
    yard.click("tab_output_log");
    let wider = width(&yard);
    assert!(wider > before + 60.0, "{before} -> {wider}");

    let file = yard.folder.path().join("editor_layout.json");
    let mut kept_tabs = BTreeMap::new();
    let yard = yard.reopen_after(|| kept_tabs = Layout::read(&file).selected_tabs);
    assert_eq!(kept_tabs["tools"], "output_log");
    assert!((width(&yard) - wider).abs() < 0.01);
}

#[test]
fn the_pointer_shows_which_way_the_edge_of_a_panel_moves() {
    let mut yard = Yard::new();
    let mut shape_on = |node: &str| {
        let at = yard.middle_of(node);
        // What a frame asks for shows in the next one.
        for _ in 0..2 {
            yard.point(at, false, false, &[]);
        }
        yard.commands.runtime_mut().platform().pointer_shape()
    };
    assert_eq!(shape_on("split_right"), PointerShape::ResizeAcross);
    assert_eq!(shape_on("split_bottom"), PointerShape::ResizeDown);
    assert_eq!(shape_on("split_outliner"), PointerShape::ResizeDown);
    assert_eq!(shape_on("viewport_image"), PointerShape::Arrow);
}

#[test]
fn panels_made_too_large_for_the_window_leave_room_for_the_3d_view() {
    let yard = Yard::new();
    let mut layout = Layout::default();
    layout.panel_sizes.insert("right".into(), 3000.0);
    layout.panel_sizes.insert("bottom".into(), 3000.0);
    let file = yard.folder.path().join("editor_layout.json");
    let yard = yard.reopen_after(|| layout.write(&file).unwrap());
    let view = yard.node("viewport_image").size_pixels;
    assert!(view.x >= 200.0 && view.y >= 60.0, "{view:?}");
    assert!(yard.node("right").max_pixels().x <= 1280.5);
}
