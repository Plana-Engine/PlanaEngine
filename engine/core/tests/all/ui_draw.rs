use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Vec2, Vec4};
use plana_core::ui_draw::{
    NO_TEXTURE, UiDrawList, UiNineSliceDraw, UiQuad, UiRect, UiRectDraw, UiScissor, UiShape,
    UiTextDraw, UiTransform, pack_color,
};

fn assert_close(actual: Vec2, expected: Vec2) {
    assert!(
        (actual - expected).length() < 1e-4,
        "{actual:?} is not {expected:?}"
    );
}
fn rect(min: Vec2, size: Vec2) -> UiRect {
    UiRect {
        min,
        size,
        ..UiRect::default()
    }
}

#[test]
fn a_rect_is_one_quad_clipped_to_the_display_by_default() {
    let mut list = UiDrawList::new(320, 240);
    let first = UiRect {
        border_width: 2.0,
        ..rect(Vec2::new(10.0, 20.0), Vec2::new(30.0, 40.0))
    };
    list.add_rect(&UiRectDraw {
        rect: first,
        fill_color: 0xFF11_2233,
        ..UiRectDraw::default()
    });
    let scissor = UiScissor {
        x: 1,
        y: 2,
        width: 3,
        height: 4,
    };
    list.add_rect(&UiRectDraw {
        rect: rect(Vec2::ZERO, Vec2::new(4.0, 8.0)),
        texture: 7,
        uv_min: Vec2::new(0.25, 0.5),
        uv_max: Vec2::new(0.75, 1.0),
        scissor: Some(scissor),
        ..UiRectDraw::default()
    });
    assert_eq!(
        (list.vertices.len(), list.indices.len(), list.commands.len()),
        (8, 12, 2)
    );
    let corners = [
        (10.0, 20.0, 0.0, 0.0),
        (40.0, 20.0, 1.0, 0.0),
        (40.0, 60.0, 1.0, 1.0),
        (10.0, 60.0, 0.0, 1.0),
    ];
    for (vertex, (x, y, u, v)) in list.vertices.iter().zip(corners) {
        assert_eq!(
            (vertex.position, vertex.uv),
            (Vec2::new(x, y), Vec2::new(u, v))
        );
        assert_eq!(vertex.color, 0xFF11_2233);
    }
    let command = &list.commands[0];
    assert_eq!(
        (command.shape, command.texture),
        (UiShape::Rect(first), NO_TEXTURE)
    );
    assert_eq!(
        (
            command.first_index,
            command.index_count,
            command.vertex_offset
        ),
        (0, 6, 0)
    );
    assert_eq!(
        command.scissor,
        UiScissor {
            x: 0,
            y: 0,
            width: 320,
            height: 240
        }
    );
    let command = &list.commands[1];
    assert_eq!(
        (command.first_index, command.vertex_offset, command.texture),
        (6, 4, 7)
    );
    assert_eq!(command.scissor, scissor);
    assert_eq!(
        (list.vertices[4].uv, list.vertices[6].uv),
        (Vec2::new(0.25, 0.5), Vec2::new(0.75, 1.0))
    );
    assert_eq!(list.indices[6..], [0, 1, 2, 0, 2, 3]);
    list.clear();
    assert!(list.is_empty() && list.vertices.is_empty());
}

#[test]
fn a_rect_turns_its_corners_about_its_center() {
    let mut list = UiDrawList::new(320, 240);
    let turned = UiRect {
        rotation: Degrees(90.0).into(),
        ..rect(Vec2::new(10.0, 20.0), Vec2::new(40.0, 20.0))
    };
    list.add_rect(&UiRectDraw {
        rect: turned,
        ..UiRectDraw::default()
    });
    assert_close(list.vertices[0].position, Vec2::new(40.0, 10.0));
    assert_eq!(list.commands[0].shape, UiShape::Rect(turned));
}

#[test]
fn a_nine_slice_keeps_the_corners_at_their_size_and_stretches_the_rest() {
    let mut list = UiDrawList::new(320, 240);
    list.add_nine_slice(&UiNineSliceDraw {
        min: Vec2::new(10.0, 20.0),
        size: Vec2::new(100.0, 50.0),
        slice_image_pixels: Vec4::splat(8.0),
        image_size_pixels: Vec2::splat(32.0),
        scale: 2.0,
        texture: 5,
        ..UiNineSliceDraw::default()
    });
    let command = &list.commands[0];
    assert_eq!(
        (command.shape, command.index_count, command.texture),
        (UiShape::Triangles, 54, 5)
    );
    let vertex = |index: usize| (list.vertices[index].position, list.vertices[index].uv);
    assert_eq!(list.vertices.len(), 16);
    assert_eq!(vertex(5), (Vec2::new(26.0, 36.0), Vec2::splat(0.25)));
    assert_eq!(vertex(10), (Vec2::new(94.0, 54.0), Vec2::splat(0.75)));
    assert_eq!(vertex(15), (Vec2::new(110.0, 70.0), Vec2::splat(1.0)));
}

#[test]
fn a_nine_slice_shrinks_corners_that_do_not_fit() {
    let mut list = UiDrawList::default();
    let draw = UiNineSliceDraw {
        size: Vec2::new(30.0, 100.0),
        slice_image_pixels: Vec4::new(20.0, 10.0, 20.0, 10.0),
        image_size_pixels: Vec2::splat(64.0),
        ..UiNineSliceDraw::default()
    };
    list.add_nine_slice(&draw);
    assert_eq!(
        [1, 2].map(|index: usize| list.vertices[index].position.x),
        [15.0, 15.0]
    );
    assert_eq!(
        [0, 4, 8].map(|index: usize| list.vertices[index].position.y),
        [0.0, 10.0, 90.0]
    );
    list.add_nine_slice(&UiNineSliceDraw {
        size: Vec2::new(0.0, 10.0),
        ..draw
    });
    list.add_nine_slice(&UiNineSliceDraw {
        image_size_pixels: Vec2::ZERO,
        ..draw
    });
    assert_eq!(list.commands.len(), 1);
}

#[test]
fn a_transform_scales_and_turns_about_its_pivot() {
    assert_eq!(
        UiTransform::default().apply(Vec2::new(3.0, 4.0)),
        Vec2::new(3.0, 4.0)
    );
    let turn = UiTransform {
        pivot: Vec2::splat(10.0),
        pivot_position: Vec2::new(100.0, 50.0),
        scale: Vec2::splat(2.0),
        rotation: Radians::from(Degrees(90.0)),
    };
    assert_close(turn.apply(Vec2::splat(10.0)), Vec2::new(100.0, 50.0));
    assert_close(turn.apply(Vec2::new(11.0, 10.0)), Vec2::new(100.0, 52.0));
}

#[test]
fn text_draws_the_visible_share_of_its_letters() {
    let letter = |x| UiQuad {
        min: Vec2::new(x, 0.0),
        size: Vec2::splat(8.0),
        ..UiQuad::default()
    };
    let quads = [0.0, 10.0, 20.0, 30.0].map(letter);
    let mut list = UiDrawList::new(320, 240);
    let draw = UiTextDraw {
        quads: &quads,
        offset: Vec2::new(100.0, 50.0),
        grow_pixels: 1.5,
        visible_ratio: 0.4,
        ..UiTextDraw::default()
    };
    list.add_sdf_text(&draw);
    assert_eq!((list.vertices.len(), list.indices.len()), (8, 12));
    assert_eq!(list.vertices[4].position, Vec2::new(110.0, 50.0));
    assert_eq!(list.indices[6..], [4, 5, 6, 4, 6, 7]);
    assert_eq!(
        list.commands[0].shape,
        UiShape::SdfText { grow_pixels: 1.5 }
    );
    list.add_sdf_text(&UiTextDraw {
        visible_ratio: 0.0,
        ..draw
    });
    assert_eq!(list.commands.len(), 1);
}

#[test]
fn an_appended_list_draws_after_and_points_at_its_copied_vertices() {
    let list_of = |color| {
        let mut list = UiDrawList::default();
        list.add_rect(&UiRectDraw {
            fill_color: color,
            ..UiRectDraw::default()
        });
        list
    };
    let (mut below, above) = (list_of(0xFF00_00FF), list_of(0xFF00_FF00));
    below.append(&above);
    assert_eq!(
        (
            below.commands.len(),
            below.vertices.len(),
            below.indices.len()
        ),
        (2, 8, 12)
    );
    assert_eq!(
        (
            below.commands[0].first_index,
            below.commands[0].vertex_offset
        ),
        (0, 0)
    );
    assert_eq!(
        (
            below.commands[1].first_index,
            below.commands[1].vertex_offset
        ),
        (6, 4)
    );
    assert_eq!(below.vertices[4].color, 0xFF00_FF00);
}

#[test]
fn a_color_packs_with_red_in_the_lowest_byte() {
    assert_eq!(pack_color(Vec4::new(1.0, 0.5, 0.0, 2.0)), 0xFF00_80FF);
}

#[test]
fn only_an_opaque_rect_or_image_over_the_whole_display_hides_the_scene() {
    let hides = |change: fn(&mut UiRectDraw)| {
        let mut list = UiDrawList::new(320, 240);
        let mut page = UiRectDraw {
            rect: rect(Vec2::ZERO, Vec2::new(320.0, 240.0)),
            ..UiRectDraw::default()
        };
        change(&mut page);
        list.add_rect(&UiRectDraw::default());
        list.add_rect(&page);
        list.hides_scene(|texture| [NO_TEXTURE, 4].contains(&texture))
    };
    assert!(hides(|_| {}));
    assert!(hides(|page| page.texture = 4));
    assert!(hides(|page| {
        page.rect.border_width = 4.0;
        page.rect.border_color = 0xFF00_0000;
    }));
    let not_hiding: [fn(&mut UiRectDraw); 9] = [
        |page| page.fill_color = 0xFEFF_FFFF,
        |page| page.texture = 3,
        |page| page.rect.size.x = 319.0,
        |page| page.rect.min.y = 0.5,
        |page| page.rect.corner_radii.x = 4.0,
        |page| page.rect.rotation = Radians(0.01),
        |page| page.rect.radial_fraction = 0.9,
        |page| page.rect.border_width = 4.0,
        |page| page.rect.gradient_direction = Vec2::new(1.0, 0.0),
    ];
    for change in not_hiding {
        assert!(!hides(change));
    }
    assert!(!UiDrawList::new(320, 240).hides_scene(|_| true));
}
