//! What an edit changed in the picture.

use std::path::PathBuf;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_platform::disk::path_text;
use plana_render::Picture;
use plana_runtime::runtime::Runtime;

use super::paths::{find_readable_file, find_writable_capture_png};
use crate::EditorCommands;
use crate::capture_metadata::read_capture_metadata;
use crate::command::EditorCommand;
use crate::image_sheet::{PixelRect, draw_part, filled_picture};
use crate::world_editor::refused;
use plana_pictures::file::{read_png, save_png};

/// Two captures of one unchanged moment differ by less than this in every channel.
const VISIBLE_DIFFERENCE: u8 = 8;

pub fn commands() -> Vec<EditorCommand> {
    vec![EditorCommand::control(
        "capture_compare",
        "See what an edit changed: writes one PNG with the changed part of two render_capture PNGs, before, after and \
         difference (4x, red = changed). Refuses captures that differ in more than the edit (scene, game time, \
         camera, image size, visualization mode) and says how to take 'After' again. To judge an edit, look at the \
         PNG; the numbers only say how much changed, not whether it is better",
        compare,
    )]
}

#[derive(Clone, Debug, Reflect)]
struct Compare {
    /// A render_capture PNG from before the edit
    #[field(required)]
    before: String,
    /// A render_capture PNG from after it
    #[field(required)]
    after: String,
    /// PNG to write, e.g. 'capture/<name>.png'
    #[field(required)]
    path: String,
}

struct Capture {
    file: PathBuf,
    metadata: Json,
    picture: Picture,
}

impl Capture {
    fn open(runtime: &Runtime, path: &str) -> Result<Self> {
        let file = find_readable_file(runtime, path)?;
        Ok(Self {
            metadata: read_capture_metadata(runtime, path, None)?,
            picture: read_png(&file)?,
            file,
        })
    }
}

fn compare(commands: &mut EditorCommands, params: Compare) -> Result<Json> {
    let runtime = commands.runtime();
    let before = Capture::open(runtime, &params.before)?;
    let after = Capture::open(runtime, &params.after)?;
    let output = find_writable_capture_png(runtime, &params.path)?;
    if output == before.file || output == after.file {
        return Err(refused("Path would overwrite one of the two captures"));
    }
    let unlike = find_unlike_conditions(&before, &after);
    if !unlike.is_empty() {
        return Err(refused(format!(
            "the two captures were not taken under the same conditions, so their difference would not show the edit \
             alone. Capture 'After' again with these the same (before vs after):\n- {}",
            unlike.join("\n- ")
        )));
    }

    let change = Change::between(&before.picture, &after.picture);
    let shown = change.choose_shown_part(&before.picture);
    let difference = draw_difference(&before.picture, &after.picture);
    let is_side_by_side = shown.width <= shown.height * 2;
    let pictures = [&before.picture, &after.picture, &difference];
    let sheet = make_sheet(pictures, shown, is_side_by_side);
    save_png(&output, &sheet, None)?;

    let mut answer = json_object! {
        "Path": path_text(&output),
        "Width": sheet.width,
        "Height": sheet.height,
        "Order": if is_side_by_side {
            "left to right: before, after, difference"
        } else {
            "top to bottom: before, after, difference"
        },
        "ShownPart": json_object! {
            "X": shown.x, "Y": shown.y, "Width": shown.width, "Height": shown.height,
        },
        "ChangedPixelRatio": change.pixels as f64 / pixels_of(&before.picture).len() as f64,
        "LargestChannelDifference": change.largest,
        "Rmse": measure_rmse(&before.picture, &after.picture),
        "Ssim": measure_ssim(&before.picture, &after.picture),
        "ChangedSettings": list_changed_settings(&before.metadata, &after.metadata),
    };
    if change.largest == 0 {
        answer.set(
            "Warning",
            "no visible change: the edit did not reach this picture (not applied, hidden or out of view)",
        );
    } else if change.pixels == 0 {
        answer.set(
            "Warning",
            format!(
                "no visible change: the pictures differ by at most {} of 255 a channel, which two captures of one \
                 moment can too; make the edit stronger to see whether it is the cause",
                change.largest
            ),
        );
    }
    Ok(answer)
}

/// What must be the same for a difference between the two pictures to come from the edit alone. Each line says how to
/// capture 'After' again.
fn find_unlike_conditions(before: &Capture, after: &Capture) -> Vec<String> {
    let mut unlike = Vec::new();
    let size = |capture: &Capture| format!("{}x{}", capture.picture.width, capture.picture.height);
    if size(before) != size(after) {
        unlike.push(format!("image size: {} vs {}", size(before), size(after)));
    }
    let (before, after) = (&before.metadata, &after.metadata);
    let mut check_same = |name: &str, before: &Json, after: &Json| {
        if before != after {
            let (before, after) = (before.to_compact_text(), after.to_compact_text());
            unlike.push(format!("{name}: {before} vs {after}"));
        }
    };
    let mode = |metadata: &Json| {
        let render = metadata.get("Tuning").get("render");
        render.get("VisualizationMode").clone()
    };
    check_same("Scene", before.get("Scene"), after.get("Scene"));
    check_same(
        "FixedTickHz",
        before.get("FixedTickHz"),
        after.get("FixedTickHz"),
    );
    check_same("VisualizationMode", &mode(before), &mode(after));
    let time = find_unlike_time(before, after);
    if time.is_none() {
        check_same("Sequences", before.get("Sequences"), after.get("Sequences"));
    }
    unlike.extend(time);
    unlike.extend(find_unlike_camera(before, after));
    unlike
}

fn find_unlike_time(before: &Json, after: &Json) -> Option<String> {
    let time_sec = |metadata: &Json| metadata.get("TimeSec").as_f64();
    let (Some(before_sec), Some(after_sec)) = (time_sec(before), time_sec(after)) else {
        return Some(
            "TimeSec: a capture does not say its game time; take it again with render_capture"
                .to_owned(),
        );
    };
    let tick_hz = before.get("FixedTickHz").as_f64().unwrap_or(60.0).max(1.0);
    let ticks = (before_sec * tick_hz).round();
    ((before_sec - after_sec).abs() > 0.5 / tick_hz).then(|| {
        format!(
            "TimeSec: {before_sec:.3} vs {after_sec:.3} s of game time; sim_stop (keeps your edits), then sim_step \
             Frames={ticks}, then render_capture"
        )
    })
}

fn find_unlike_camera(before: &Json, after: &Json) -> Option<String> {
    /// Far under what one pixel of an image can show.
    const TOLERANCE: f64 = 1e-4;
    let (from, to) = (before.get("DrawnCamera"), after.get("DrawnCamera"));
    if !from.is_object() || !to.is_object() {
        return Some(
            "camera: a capture does not say where it was drawn from; take it again with render_capture"
                .to_owned(),
        );
    }
    let view = before.find("View");
    if view.is_some() == after.contains("View") && is_nearly_equal(from, to, TOLERANCE) {
        return None;
    }
    Some(match view {
        Some(view) => format!(
            "camera: pass render_capture the same View: {}",
            view.to_compact_text()
        ),
        None => format!(
            "camera: drawn from {} vs {}; pass both captures the same View to hold it still",
            from.get("Position").to_compact_text(),
            to.get("Position").to_compact_text()
        ),
    })
}

fn is_nearly_equal(a: &Json, b: &Json, tolerance: f64) -> bool {
    if let (Some(a), Some(b)) = (a.as_f64(), b.as_f64()) {
        return (a - b).abs() <= tolerance;
    }
    if a.is_array() && b.is_array() {
        let (a, b) = (a.elements(), b.elements());
        let mut pairs = a.iter().zip(b);
        return a.len() == b.len() && pairs.all(|(a, b)| is_nearly_equal(a, b, tolerance));
    }
    if a.is_object() && b.is_object() {
        let is_in_b = |(key, value): (&String, &Json)| {
            b.find(key)
                .is_some_and(|other| is_nearly_equal(value, other, tolerance))
        };
        return a.members().len() == b.members().len() && a.members().iter().all(is_in_b);
    }
    a == b
}

/// Not a reason to refuse: these may be the edit itself.
fn list_changed_settings(before: &Json, after: &Json) -> Json {
    let mut changed = Json::object();
    for part in ["Tuning", "Build"] {
        list_changed_values(part, before.get(part), after.get(part), &mut changed);
    }
    for component in ["Exposure", "DepthOfField"] {
        let of_camera = |metadata: &'_ Json| {
            metadata
                .get("Camera")
                .get("Components")
                .get(component)
                .clone()
        };
        let path = format!("camera.{component}");
        list_changed_values(&path, &of_camera(before), &of_camera(after), &mut changed);
    }
    changed
}

fn list_changed_values(path: &str, before: &Json, after: &Json, changed: &mut Json) {
    if before.is_object() && after.is_object() {
        for (name, value) in before.members() {
            list_changed_values(&format!("{path}.{name}"), value, after.get(name), changed);
        }
    } else if before != after {
        changed.set(
            path,
            json_object! { "Before": before.clone(), "After": after.clone() },
        );
    }
}

fn pixels_of(picture: &Picture) -> &[[u8; 4]] {
    picture.rgba8.as_chunks().0
}

/// How far a pixel is from another, in the channel where they differ most.
fn largest_difference(a: &[u8], b: &[u8]) -> u8 {
    let differences = a.iter().zip(b).map(|(a, b)| a.abs_diff(*b));
    differences.max().unwrap_or_default()
}

struct Change {
    /// Those in which a person could see it.
    pixels: usize,
    /// Of one channel, also where it cannot be seen.
    largest: u8,
    /// Around the pixels above.
    part: Option<PixelRect>,
}

impl Change {
    fn between(before: &Picture, after: &Picture) -> Self {
        let mut change = Self {
            pixels: 0,
            largest: 0,
            part: None,
        };
        let (mut left, mut top, mut right, mut bottom) = (u32::MAX, u32::MAX, 0, 0);
        let pairs = pixels_of(before).iter().zip(pixels_of(after));
        for (index, (before_pixel, after_pixel)) in pairs.enumerate() {
            let difference = largest_difference(&before_pixel[..3], &after_pixel[..3]);
            change.largest = change.largest.max(difference);
            if difference < VISIBLE_DIFFERENCE {
                continue;
            }
            let (x, y) = (index as u32 % before.width, index as u32 / before.width);
            change.pixels += 1;
            left = left.min(x);
            top = top.min(y);
            right = right.max(x + 1);
            bottom = bottom.max(y + 1);
        }
        if change.pixels > 0 {
            change.part = Some(PixelRect {
                x: left,
                y: top,
                width: right - left,
                height: bottom - top,
            });
        }
        change
    }

    /// The changed part with some of what is around it, at least a quarter of the picture a side.
    fn choose_shown_part(&self, picture: &Picture) -> PixelRect {
        let whole = PixelRect {
            x: 0,
            y: 0,
            width: picture.width,
            height: picture.height,
        };
        let widened = |start: u32, length: u32, limit: u32| {
            let shown = (length + length / 4).max(limit / 4).clamp(1, limit);
            let margin = shown.saturating_sub(length) / 2;
            (start.saturating_sub(margin).min(limit - shown), shown)
        };
        self.part.map_or(whole, |part| {
            let (x, width) = widened(part.x, part.width, picture.width);
            let (y, height) = widened(part.y, part.height, picture.height);
            PixelRect {
                x,
                y,
                width,
                height,
            }
        })
    }
}

/// Red where the pictures differ, four times as strong, over a dark picture of the scene.
fn draw_difference(before: &Picture, after: &Picture) -> Picture {
    let pairs = pixels_of(before).iter().zip(pixels_of(after));
    let pixels = pairs.flat_map(|(before, after)| {
        let red = largest_difference(before, after).saturating_mul(4);
        [red, after[1] / 4, (255 - red) / 4, 255]
    });
    Picture {
        width: before.width,
        height: before.height,
        rgba8: pixels.collect(),
    }
}

/// The same part of each picture next to each other or below each other.
fn make_sheet(pictures: [&Picture; 3], part: PixelRect, is_side_by_side: bool) -> Picture {
    const GAP: u32 = 8;
    let (step_x, step_y) = if is_side_by_side {
        (part.width + GAP, 0)
    } else {
        (0, part.height + GAP)
    };
    let mut sheet = filled_picture(part.width + 2 * step_x, part.height + 2 * step_y, 255);
    for (index, picture) in (0..).zip(pictures) {
        let place = PixelRect {
            x: index * step_x,
            y: index * step_y,
            ..part
        };
        draw_part(picture, part, &mut sheet, place);
    }
    sheet
}

/// Root mean square of the differences of all channels, 1 being white.
fn measure_rmse(before: &Picture, after: &Picture) -> f64 {
    let pairs = before.rgba8.iter().zip(&after.rgba8);
    let squares = pairs.map(|(before, after)| {
        let difference = f64::from(before.abs_diff(*after)) / 255.0;
        difference * difference
    });
    (squares.sum::<f64>() / before.rgba8.len() as f64).sqrt()
}

/// How alike the structure of the brightness is (SSIM), as the mean over blocks of 8 by 8 pixels; 1 is the same.
fn measure_ssim(before: &Picture, after: &Picture) -> f64 {
    const BLOCK: usize = 8;
    const C1: f64 = 0.01 * 0.01;
    const C2: f64 = 0.03 * 0.03;
    let (width, height) = (before.width as usize, before.height as usize);
    let luma = |picture: &Picture| -> Vec<f64> {
        let pixels = pixels_of(picture).iter();
        pixels
            .map(|&[red, green, blue, _]| {
                (0.2126 * f64::from(red) + 0.7152 * f64::from(green) + 0.0722 * f64::from(blue))
                    / 255.0
            })
            .collect()
    };
    let (before, after) = (luma(before), luma(after));
    let similarity = |left: usize, top: usize| {
        let places = (top..height.min(top + BLOCK)).flat_map(|y| {
            let columns = left..width.min(left + BLOCK);
            columns.map(move |x| y * width + x)
        });
        let places: Vec<usize> = places.collect();
        let mean = |value: &dyn Fn(usize) -> f64| {
            places.iter().map(|&place| value(place)).sum::<f64>() / places.len() as f64
        };
        let mean_a = mean(&|place| before[place]);
        let mean_b = mean(&|place| after[place]);
        let variance_a = mean(&|place| (before[place] - mean_a).powi(2));
        let variance_b = mean(&|place| (after[place] - mean_b).powi(2));
        let covariance = mean(&|place| (before[place] - mean_a) * (after[place] - mean_b));
        (2.0 * mean_a * mean_b + C1) * (2.0 * covariance + C2)
            / ((mean_a * mean_a + mean_b * mean_b + C1) * (variance_a + variance_b + C2))
    };
    let tops = (0..height).step_by(BLOCK);
    let blocks = tops.flat_map(|top| (0..width).step_by(BLOCK).map(move |left| (left, top)));
    let similarities: Vec<_> = blocks.map(|(left, top)| similarity(left, top)).collect();
    similarities.iter().sum::<f64>() / similarities.len() as f64
}
