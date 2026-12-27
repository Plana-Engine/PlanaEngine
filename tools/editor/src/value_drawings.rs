//! Pictures of colors and curves, for the rows of fields and for the value editor.

use plana_core::math::{Vec2, Vec4};
use plana_core::string_id::StringId;
use plana_core::ui_draw::pack_color;
use plana_ui::UiDrawing;

use crate::color::{PickedColor, show_linear};
use crate::fields::{FieldRow, FieldValue, OpenValue, RowSource, ValueShape};
use crate::life_keys::{KeyRange, LifeKey, color_at, read_color, read_life_keys};
use crate::shape_painter::{ShapePainter, paint_shapes};
use crate::shell::Shell;

const LINE_PIXELS: f32 = 2.0;
const LINE_COLOR: u32 = 0xFFE8_B060;
const GUIDE_COLOR: u32 = 0x30FF_FFFF;
const HANDLE_COLOR: u32 = 0xFFD0_D0D0;
const SELECTED_COLOR: u32 = 0xFF40_C8FF;
const DARK_COLOR: u32 = 0xFF10_1010;
const WHITE_COLOR: u32 = 0xFFFF_FFFF;

/// Around the graph, so that the handles of the first and the last key are inside.
pub(crate) const EDGE: Vec2 = Vec2::splat(8.0);

/// The place that is `share` of the way through what `edge` leaves of the size.
pub(crate) fn place_in(size: Vec2, edge: Vec2, share: Vec2) -> Vec2 {
    edge + (size - edge * 2.0) * share
}

fn add_plain(painter: &mut ShapePainter, min: Vec2, max: Vec2, color: Vec4) {
    painter.add_grid(min, max, 1, 1, |_, _| color);
}

fn add_checker(painter: &mut ShapePainter, min: Vec2, max: Vec2) {
    const SQUARE_PIXELS: f32 = 6.0;
    let count = ((max - min) / SQUARE_PIXELS).ceil();
    for row in 0..count.y as u32 {
        for column in 0..count.x as u32 {
            let shade = if (row + column) % 2 == 0 { 0.45 } else { 0.75 };
            let corner = min + Vec2::new(column as f32, row as f32) * SQUARE_PIXELS;
            let end = (corner + Vec2::splat(SQUARE_PIXELS)).min(max);
            add_plain(painter, corner, end, Vec4::new(shade, shade, shade, 1.0));
        }
    }
}

/// The color with its alpha over the color alone, so that a transparent one still shows what it is.
fn add_color(painter: &mut ShapePainter, min: Vec2, max: Vec2, linear: Vec4) {
    let shown = show_linear(linear);
    let middle = f32::midpoint(min.y, max.y);
    let upper_end = Vec2::new(max.x, middle);
    add_checker(painter, min, upper_end);
    add_plain(painter, min, upper_end, shown);
    add_plain(
        painter,
        Vec2::new(min.x, middle),
        max,
        shown.truncate().extend(1.0),
    );
}

fn add_gradient(painter: &mut ShapePainter, min: Vec2, max: Vec2, keys: &[LifeKey]) {
    add_checker(painter, min, max);
    painter.add_grid(min, max, 64, 1, |life, _| {
        show_linear(color_at(keys, f64::from(life)))
    });
}

/// `points` are the keys; before the first and after the last one the value stays.
fn add_curve(painter: &mut ShapePainter, points: &[Vec2], width: f32) {
    let (Some(first), Some(last)) = (points.first(), points.last()) else {
        return;
    };
    let mut from = Vec2::new(0.0, first.y);
    for &point in points.iter().chain([&Vec2::new(width, last.y)]) {
        painter.add_line(from, point, LINE_PIXELS, LINE_COLOR);
        from = point;
    }
}

fn place_key(size: Vec2, edge: Vec2, key: &LifeKey, height: f32) -> Vec2 {
    place_in(size, edge, Vec2::new(key.life as f32, 1.0 - height))
}

fn draw_preview(value: &FieldValue) -> UiDrawing {
    const SIZE: Vec2 = Vec2::new(160.0, 18.0);
    paint_shapes(SIZE, |painter| {
        if value.shape == ValueShape::Plain {
            add_color(painter, Vec2::ZERO, SIZE, read_color(&value.current));
            return;
        }
        let keys = read_life_keys(&value.current);
        if value.is_color() {
            add_gradient(painter, Vec2::ZERO, SIZE, &keys);
        } else {
            let range = KeyRange::of(&keys);
            let edge = Vec2::new(0.0, 2.0);
            let place = |key| place_key(SIZE, edge, key, range.height_of(LifeKey::number(key)));
            let points: Vec<_> = keys.iter().map(place).collect();
            add_curve(painter, &points, SIZE.x);
        }
    })
}

/// The swatches of colors and the small curves of keys.
pub(crate) fn draw_previews(shell: &mut Shell, list: &str, rows: &mut [FieldRow]) {
    for (place, row) in rows.iter_mut().enumerate() {
        if let RowSource::Value(value) = &row.source
            && value.opens_editor()
        {
            row.item.drawing = format!("{list}:{place}");
            let name = StringId::new(&row.item.drawing);
            shell.ui_mut().set_drawing(name, draw_preview(value));
        }
    }
}

/// Where the value editor's graph shows the key.
pub(crate) fn find_handle(size: Vec2, open: &OpenValue, range: KeyRange, key: &LifeKey) -> Vec2 {
    let height = if open.field.is_color() {
        0.0
    } else {
        range.height_of(key.number())
    };
    place_key(size, EDGE, key, height)
}

pub(crate) fn draw_graph(size: Vec2, open: &OpenValue, range: KeyRange) -> UiDrawing {
    const HANDLE_HALF: f32 = 4.0;
    let keys = open.keys();
    let points: Vec<_> = keys
        .iter()
        .map(|key| find_handle(size, open, range, key))
        .collect();
    paint_shapes(size, |painter| {
        if open.field.is_color() {
            let end = Vec2::new(size.x - EDGE.x, size.y - EDGE.y * 2.0);
            add_gradient(painter, EDGE, end, keys);
        } else {
            for quarter in 0..=4 {
                let share = quarter as f32 / 4.0;
                let at = |x, y| place_in(size, EDGE, Vec2::new(x, y));
                painter.add_line(at(share, 0.0), at(share, 1.0), 1.0, GUIDE_COLOR);
                painter.add_line(at(0.0, share), at(1.0, share), 1.0, GUIDE_COLOR);
            }
            add_curve(painter, &points, size.x);
        }
        for (place, &point) in points.iter().enumerate() {
            let is_selected = place == open.selected();
            let color = if is_selected {
                SELECTED_COLOR
            } else {
                HANDLE_COLOR
            };
            painter.add_square(point, HANDLE_HALF + 1.5, DARK_COLOR);
            painter.add_square(point, HANDLE_HALF, color);
        }
    })
}

/// Saturation to the right, value to the top.
pub(crate) fn draw_square(size: Vec2, picked: PickedColor) -> UiDrawing {
    paint_shapes(size, |painter| {
        painter.add_grid(Vec2::ZERO, size, 24, 24, |across, down| {
            let shown = PickedColor {
                saturation: across,
                value: 1.0 - down,
                ..picked
            };
            shown.to_screen().extend(1.0)
        });
        let at = size * Vec2::new(picked.saturation, 1.0 - picked.value);
        painter.add_square(at, 6.0, DARK_COLOR);
        painter.add_square(at, 5.0, WHITE_COLOR);
        painter.add_square(at, 3.5, pack_color(picked.to_screen().extend(1.0)));
    })
}

fn add_mark(painter: &mut ShapePainter, size: Vec2, share: f32) {
    let start = Vec2::new(0.0, size.y * share);
    let end = Vec2::new(size.x, start.y);
    painter.add_line(start, end, 4.0, DARK_COLOR);
    painter.add_line(start, end, 2.0, WHITE_COLOR);
}
pub(crate) fn draw_hues(size: Vec2, picked: PickedColor) -> UiDrawing {
    paint_shapes(size, |painter| {
        painter.add_grid(Vec2::ZERO, size, 1, 6, |_, down| {
            let pure = PickedColor {
                hue: down,
                saturation: 1.0,
                ..PickedColor::default()
            };
            pure.to_screen().extend(1.0)
        });
        add_mark(painter, size, picked.hue);
    })
}
pub(crate) fn draw_alphas(size: Vec2, picked: PickedColor) -> UiDrawing {
    paint_shapes(size, |painter| {
        add_checker(painter, Vec2::ZERO, size);
        let shown = picked.to_screen();
        painter.add_grid(Vec2::ZERO, size, 1, 1, |_, down| shown.extend(1.0 - down));
        add_mark(painter, size, 1.0 - picked.alpha);
    })
}

/// The color as it was, and as it is now.
pub(crate) fn draw_before_and_now(size: Vec2, before: Vec4, now: Vec4) -> UiDrawing {
    let middle = size.x * 0.5;
    paint_shapes(size, |painter| {
        add_color(painter, Vec2::ZERO, Vec2::new(middle, size.y), before);
        add_color(painter, Vec2::new(middle, 0.0), size, now);
    })
}
