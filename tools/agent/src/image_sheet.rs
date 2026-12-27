//! Several pictures on one.

use plana_render::Picture;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PixelRect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

pub fn filled_picture(width: u32, height: u32, value: u8) -> Picture {
    Picture {
        width,
        height,
        rgba8: vec![value; width as usize * height as usize * 4],
    }
}

/// Draws a part of a picture as large as `to`; each pixel becomes the mean of those it covers.
pub fn draw_part(source: &Picture, from: PixelRect, sheet: &mut Picture, to: PixelRect) {
    // The pixels of the source, along one axis, that the pixel `at` covers.
    let covered = |at: u32, start: u32, length: u32, to_length: u32| {
        let first = start + at * length / to_length;
        let end = start + (at + 1) * length / to_length;
        first..end.max(first + 1)
    };
    for y in 0..to.height {
        let rows = covered(y, from.y, from.height, to.height);
        for x in 0..to.width {
            let columns = covered(x, from.x, from.width, to.width);
            let mut sum = [0_u32; 4];
            for row in rows.clone() {
                for column in columns.clone() {
                    let pixel = pixel_index(source, column, row);
                    for (sum, value) in sum.iter_mut().zip(&source.rgba8[pixel..pixel + 4]) {
                        *sum += u32::from(*value);
                    }
                }
            }
            let count = (rows.len() * columns.len()) as u32;
            let pixel = pixel_index(sheet, to.x + x, to.y + y);
            for (value, sum) in sheet.rgba8[pixel..pixel + 4].iter_mut().zip(sum) {
                *value = ((sum + count / 2) / count) as u8;
            }
        }
    }
}

fn pixel_index(picture: &Picture, x: u32, y: u32) -> usize {
    (y as usize * picture.width as usize + x as usize) * 4
}
