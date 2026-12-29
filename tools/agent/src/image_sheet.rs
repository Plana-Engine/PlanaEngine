//! Several pictures on one.

use plana_core::json::Json;
use plana_core::json_object;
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

const MAX_COLUMNS: u32 = 4;

/// The stills of a film, row by row.
pub struct StillSheet {
    pub picture: Picture,
    pub cell: (u32, u32),
    /// When and where each still is.
    pub stills: Vec<Json>,
    still_count: u32,
    max_cell_width: u32,
}

impl StillSheet {
    pub fn new(still_count: u32, max_cell_width: u32) -> Self {
        Self {
            picture: filled_picture(0, 0, 0),
            cell: (0, 0),
            stills: Vec::new(),
            still_count,
            max_cell_width,
        }
    }

    /// Columns and rows.
    pub fn grid(still_count: u32) -> (u32, u32) {
        let columns = f64::from(still_count).sqrt().ceil().min(MAX_COLUMNS.into()) as u32;
        (columns, still_count.div_ceil(columns))
    }

    /// The first still gives the size of all.
    pub fn draw(&mut self, still: &Picture, at_sec: f64) {
        let index = self.stills.len() as u32;
        let (columns, rows) = Self::grid(self.still_count);
        if index == 0 {
            let width = still.width.min(self.max_cell_width);
            self.cell = (width, (width * still.height / still.width).max(1));
            self.picture = filled_picture(width * columns, self.cell.1 * rows, 0);
        }
        let (width, height) = self.cell;
        let (column, row) = (index % columns, index / columns);
        let from = PixelRect {
            width: still.width,
            height: still.height,
            ..PixelRect::default()
        };
        let to = PixelRect {
            x: column * width,
            y: row * height,
            width,
            height,
        };
        draw_part(still, from, &mut self.picture, to);
        self.stills.push(json_object! {
            "at_sec": at_sec,
            "column": column,
            "row": row,
        });
    }

    /// A film that ends early leaves rows empty.
    pub fn cut_empty_rows(&mut self) {
        let (columns, _) = Self::grid(self.still_count);
        let rows = (self.stills.len() as u32).div_ceil(columns);
        self.picture.height = rows * self.cell.1;
        let bytes = self.picture.width as usize * self.picture.height as usize * 4;
        self.picture.rgba8.truncate(bytes);
    }
}
