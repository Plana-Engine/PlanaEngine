use plana_core::angle::Radians;
use plana_core::math::{Vec2, Vec4};
use plana_core::measuring::Measuring;
use plana_core::ui_draw::{NO_TEXTURE, UiDrawList, UiRect, UiRectDraw, UiScissor};
use plana_render::SCENE_PICTURE;

use crate::pictures::{
    assert_looks_like, assert_no_complaints, engine_assets, largest_difference, made_texture,
    open_renderer, pixel, sunlit_shapes,
};

const SIZE: (u32, u32) = (320, 180);

fn rect(x: f32, y: f32, width: f32, height: f32) -> UiRect {
    UiRect {
        min: Vec2::new(x, y),
        size: Vec2::new(width, height),
        ..UiRect::default()
    }
}

fn list_of(draws: impl IntoIterator<Item = UiRectDraw>) -> UiDrawList {
    let mut list = UiDrawList::new(SIZE.0, SIZE.1);
    for draw in draws {
        list.add_rect(&draw);
    }
    list
}

/// Rounded, with a border, with a gradient, cut off, and swept by a clock hand.
fn shapes() -> UiDrawList {
    let filled = |fill_color, rect| UiRectDraw {
        rect,
        fill_color,
        ..UiRectDraw::default()
    };
    list_of([
        filled(
            0xFF20_20E0,
            UiRect {
                corner_radii: Vec4::splat(24.0),
                ..rect(16.0, 16.0, 96.0, 64.0)
            },
        ),
        filled(
            0xFFE0_3020,
            UiRect {
                corner_radii: Vec4::splat(8.0),
                border_width: 6.0,
                border_color: 0xFFFF_FFFF,
                ..rect(128.0, 16.0, 96.0, 64.0)
            },
        ),
        filled(
            0xC020_C020,
            UiRect {
                corner_radii: Vec4::new(0.0, 24.0, 0.0, 24.0),
                gradient_direction: Vec2::new(1.0, 0.0),
                gradient_end_color: 0xFF20_E0E0,
                ..rect(16.0, 112.0, 208.0, 48.0)
            },
        ),
        UiRectDraw {
            scissor: Some(UiScissor {
                x: 240,
                y: 16,
                width: 64,
                height: 100,
            }),
            ..filled(0xFFE0_20E0, rect(240.0, 16.0, 64.0, 140.0))
        },
        filled(
            0xFFFF_FFFF,
            UiRect {
                corner_radii: Vec4::splat(20.0),
                rotation: Radians(0.4),
                radial_fraction: 0.7,
                radial_start: Radians(0.5),
                ..rect(250.0, 120.0, 40.0, 40.0)
            },
        ),
    ])
}

#[test]
fn the_ui_of_the_game_lies_over_the_picture_only_while_it_is_there() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
    let bare = renderer.read_picture().unwrap();
    scene.ui = shapes();
    renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
    assert_looks_like(&renderer.read_picture().unwrap(), "ui_shapes.png");
    scene.ui.clear();
    renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
    let is_bare = renderer.read_picture().unwrap() == bare;
    assert!(is_bare, "the UI is still there");
    assert_no_complaints();
}

#[test]
fn the_scene_under_a_page_that_fills_the_display_is_not_drawn_and_goes_on_after_it() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    renderer.settle(&scene, &engine_assets(), SIZE).unwrap();
    renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
    let bare = renderer.read_picture().unwrap();
    let mut image = made_texture(1, 1, vec![vec![255, 255, 255, 255]]);
    image.header.is_opaque = 1;
    let image_number = SCENE_PICTURE + 1;
    renderer.set_ui_image(image_number, &image).unwrap();
    let page = |texture| {
        list_of([UiRectDraw {
            rect: rect(0.0, 0.0, SIZE.0 as f32, SIZE.1 as f32),
            fill_color: 0xFF00_C4FF,
            texture,
            ..UiRectDraw::default()
        }])
    };
    let _measuring = Measuring::start();
    for texture in [image_number, NO_TEXTURE] {
        scene.ui = page(texture);
        for _ in 0..4 {
            renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
            renderer.end_frame(None).unwrap();
        }
        let passes = &renderer.gpu_times().passes;
        assert!(!passes.is_empty() && passes.iter().all(|pass| pass.pass != "surfaces"));
    }
    let page = renderer.read_picture().unwrap();
    for (x, y) in [(0, 0), (160, 90), (319, 179)] {
        assert_eq!(pixel(&page, x, y), [255, 196, 0, 255]);
    }

    scene.ui.clear();
    renderer.draw(&scene, &engine_assets(), SIZE).unwrap();
    let after = renderer.read_picture().unwrap();
    assert!(largest_difference(&after, &bare) <= 2);
    assert_no_complaints();
}

#[test]
fn a_texture_is_drawn_until_it_is_removed_and_does_not_repeat_at_its_edges() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let texture = SCENE_PICTURE + 1;
    renderer.set_ui_grey(texture, (2, 1), &[0, 255]).unwrap();
    assert!(renderer.set_ui_grey(texture, (2, 1), &[0]).is_err());
    let list = list_of([UiRectDraw {
        rect: rect(0.0, 0.0, 100.0, 100.0),
        texture,
        ..UiRectDraw::default()
    }]);
    renderer.draw_window(&list, SIZE).unwrap();
    let window = renderer.read_window().unwrap().unwrap();
    let background = pixel(&window, 200, 50);
    assert_eq!(pixel(&window, 1, 50), [0, 0, 0, 255]);
    assert_eq!(pixel(&window, 98, 50), [255, 0, 0, 255]);

    renderer.remove_ui_texture(texture);
    renderer.draw_window(&list, SIZE).unwrap();
    let window = renderer.read_window().unwrap().unwrap();
    assert_eq!(pixel(&window, 98, 50), background);
    assert_no_complaints();
}

#[test]
fn the_tools_show_the_picture_of_the_scene_in_their_window() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    renderer
        .draw(&sunlit_shapes(), &engine_assets(), (160, 90))
        .unwrap();
    // Another size makes another picture, which the tools must follow.
    renderer
        .draw(&sunlit_shapes(), &engine_assets(), (100, 60))
        .unwrap();
    let tools = list_of([UiRectDraw {
        rect: rect(10.0, 20.0, 100.0, 60.0),
        texture: SCENE_PICTURE,
        ..UiRectDraw::default()
    }]);
    renderer.draw_window(&tools, SIZE).unwrap();
    let scene = renderer.read_picture().unwrap();
    let window = renderer.read_window().unwrap().unwrap();
    assert_eq!((window.width, window.height), SIZE);
    for (x, y) in [(5, 5), (50, 30), (70, 40), (95, 55)] {
        assert_eq!(pixel(&window, x + 10, y + 20), pixel(&scene, x, y));
    }
    assert_eq!(pixel(&window, 200, 100), [23, 26, 31, 255]);
    assert_no_complaints();
}

#[test]
fn an_image_of_the_ui_that_is_too_large_does_not_break_the_frame() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let width = renderer.gpu().device.limits().max_texture_dimension_2d + 4;
    let image = made_texture(width, 1, vec![vec![255; width as usize * 4]]);
    assert!(renderer.end_frame(None).is_ok());
    let told = renderer.set_ui_image(SCENE_PICTURE + 1, &image);
    assert!(told.is_err());
    renderer.end_frame(None).unwrap();
}
