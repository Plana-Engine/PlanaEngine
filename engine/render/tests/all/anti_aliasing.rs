//! What temporal anti-aliasing does to fine detail and to edges that move, measured in front of a plain wall.

use plana_core::math::{Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_render::camera::Projection;
use plana_render::gpu_types::CHECKER_SQUARES_PER_UV;
use plana_render::scene::{BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, VisualizationMode};
use plana_render::{Picture, Renderer};

use crate::pictures::{assert_no_complaints, engine_assets, open_renderer, sunlit_shapes};

const WIDTH: u32 = 320;
const HEIGHT: u32 = 240;
const WALL_DISTANCE_M: f32 = 3.0;
const FOV_Y_RADIANS: f32 = 1.0;

fn pixels_m(pixels: f32) -> f32 {
    let wall_height_m = 2.0 * WALL_DISTANCE_M * (FOV_Y_RADIANS * 0.5).tan();
    pixels * wall_height_m / HEIGHT as f32
}

fn flat_box(x_pixels: f32, z_m: f64, size: (f32, f32), brightness: f32) -> SceneObject {
    let placement = Placement {
        position: WorldPosition::new(f64::from(pixels_m(x_pixels)), 0.0, z_m),
        scale: Vec3::new(size.0, size.1, 0.001),
        ..Placement::default()
    };
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    let mut object = SceneObject::new(0, shape, placement);
    object.tint_color = Vec3::splat(brightness).extend(1.0);
    object
}

/// The camera moves sideways, by pixels of the wall.
fn plain_wall(camera_pixels: f32, brightness: f32) -> RenderScene {
    let mut scene = RenderScene::default();
    let camera = &mut scene.camera;
    camera.world_origin = WorldPosition::new(
        f64::from(pixels_m(camera_pixels)),
        0.0,
        f64::from(WALL_DISTANCE_M),
    );
    camera.forward = Vec3::NEG_Z;
    camera.projection = Projection::Perspective {
        fov_y_radians: FOV_Y_RADIANS,
    };
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.post_process.visualization_mode = VisualizationMode::BaseColor;
    scene.objects = vec![flat_box(0.0, -0.01, (20.0, 20.0), brightness)];
    scene
}

/// Bars in front of the wall.
fn add_bars(scene: &mut RenderScene, period_pixels: f32, bar_pixels: f32, brightness: f32) {
    let place = |bar: i32| (bar - 30) as f32 * period_pixels;
    let size = (pixels_m(bar_pixels), 2.0);
    scene
        .objects
        .extend((0..60).map(|bar| flat_box(place(bar), 0.0, size, brightness)));
}

fn draw(renderer: &mut Renderer, frames: u32, scene_at: impl Fn(f32) -> RenderScene) -> Picture {
    for frame in 0..frames {
        renderer
            .draw(&scene_at(frame as f32), &engine_assets(), (WIDTH, HEIGHT))
            .unwrap();
    }
    renderer.read_picture().unwrap()
}

fn row(picture: &Picture, y: u32) -> Vec<f64> {
    let start = (y * WIDTH * 4) as usize;
    picture.rgba8[start..start + WIDTH as usize * 4]
        .chunks(4)
        .map(|pixel| f64::from(pixel[0]))
        .collect()
}

/// The middle of the middle row.
fn middle(picture: &Picture) -> Vec<f64> {
    row(picture, HEIGHT / 2)[80..WIDTH as usize - 80].to_vec()
}

fn mean(values: &[f64]) -> f64 {
    values.iter().sum::<f64>() / values.len() as f64
}

fn deviation(values: &[f64]) -> f64 {
    let mean_value = mean(values);
    let squares: Vec<_> = values.iter().map(|v| (v - mean_value).powi(2)).collect();
    mean(&squares).sqrt()
}

fn least_and_most(values: &[f64]) -> (f64, f64) {
    let least = values.iter().copied().fold(f64::INFINITY, f64::min);
    let most = values.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    (least, most)
}

#[test]
fn a_fine_texture_keeps_its_contrast() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut contrast_of = |square_pixels: f32| {
        let picture = draw(&mut renderer, 24, |_| {
            let mut scene = plain_wall(0.0, 1.0);
            let wall = &mut scene.objects[0];
            wall.shape = ObjectShape::Builtin {
                mesh: BuiltinMesh::Box,
                checker: true,
            };
            let square_m = pixels_m(square_pixels) * CHECKER_SQUARES_PER_UV as f32;
            wall.uv_scale = Vec2::splat(20.0 / square_m);
            scene
        });
        deviation(&middle(&picture))
    };
    let fine = contrast_of(1.25);
    let coarse = contrast_of(16.0);
    assert!(fine > coarse * 0.38, "{fine} of {coarse}");
    assert_no_complaints();
}

fn stripes(renderer: &mut Renderer, period_pixels: f32, pixels_per_frame: f32) -> Vec<f64> {
    let picture = draw(renderer, 48, |frame| {
        let mut scene = plain_wall(pixels_per_frame * frame, 0.1);
        add_bars(&mut scene, period_pixels, period_pixels * 0.5, 0.8);
        scene
    });
    middle(&picture)
}

#[test]
fn stripes_stay_sharp_behind_a_moving_camera_without_ringing() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // Half a pixel a frame is the step that blurs a resampled history the most.
    let still = deviation(&stripes(&mut renderer, 4.0, 0.0));
    let moving = deviation(&stripes(&mut renderer, 4.0, 0.5));
    assert!(still > 20.0, "{still}");
    assert!(moving > still * 0.6, "{moving} of {still}");

    let still = least_and_most(&stripes(&mut renderer, 6.0, 0.0));
    let moving = least_and_most(&stripes(&mut renderer, 6.0, 0.37));
    let within = moving.0 >= still.0 - 2.0 && moving.1 <= still.1 + 2.0;
    assert!(within, "{moving:?} from {still:?}");
    assert_no_complaints();
}

#[test]
fn bars_thinner_than_a_pixel_keep_their_light_in_motion() {
    const PERIOD_PIXELS: f32 = 3.3;
    const BAR_PIXELS: f32 = 0.3;
    const BAR: f32 = 0.2;
    const WALL: f32 = 0.005;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let light = |picture: &Picture| {
        let light: Vec<_> = middle(picture)
            .iter()
            .map(|value| (value / 255.0).powf(2.2))
            .collect();
        mean(&light)
    };
    let bars = light(&draw(&mut renderer, 48, |frame| {
        let mut scene = plain_wall(0.4 * frame, WALL);
        // Well behind the bars.
        scene.objects[0].placement.position = WorldPosition::new(0.0, 0.0, -0.2);
        add_bars(&mut scene, PERIOD_PIXELS, BAR_PIXELS, BAR);
        scene
    }));
    let share = BAR_PIXELS / PERIOD_PIXELS;
    let wall = light(&draw(&mut renderer, 8, |_| {
        plain_wall(0.0, BAR * share + WALL * (1.0 - share))
    }));
    assert!(bars > wall * 0.8 && bars < wall * 1.2, "{bars} for {wall}");
    assert_no_complaints();
}

/// How far the values stray from the straight line that fits them best.
fn roughness(values: &[f64]) -> f64 {
    let center = (values.len() - 1) as f64 * 0.5;
    let from_center = |index: usize| index as f64 - center;
    let mean_value = mean(values);
    let (mut slope, mut spread) = (0.0, 0.0);
    for (index, value) in values.iter().enumerate() {
        slope += value * from_center(index);
        spread += from_center(index).powi(2);
    }
    slope /= spread;
    let errors: Vec<_> = values
        .iter()
        .enumerate()
        .map(|(index, value)| value - mean_value - slope * from_center(index))
        .collect();
    deviation(&errors)
}

#[test]
fn the_trailing_edge_of_a_moving_box_is_straight() {
    const PIXELS_PER_FRAME: f32 = 2.6;
    const FRAMES: u32 = 40;
    const ROWS: u32 = 60;
    const SEARCH_PIXELS: usize = 50;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let box_pixels = |frame: f32| -60.0 + PIXELS_PER_FRAME * frame;
    let picture = draw(&mut renderer, FRAMES, |frame| {
        let box_at = |frame| {
            let mut object = flat_box(box_pixels(frame), 0.0, (0.8, 1.6), 0.8);
            object.placement.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 0.0, 8.0));
            object
        };
        let mut moving = box_at(frame);
        moving.previous_placement = Some(box_at(frame - 1.0).placement);
        let mut scene = plain_wall(0.0, 0.1);
        scene.objects.push(moving);
        scene
    });
    let center = WIDTH as usize / 2 + box_pixels((FRAMES - 1) as f32) as usize;
    let edges: Vec<_> = (0..ROWS)
        .map(|y| {
            let row = row(&picture, (HEIGHT - ROWS) / 2 + y);
            let (wall, inside) = (row[center - SEARCH_PIXELS], row[center]);
            let across = &row[center - SEARCH_PIXELS..center];
            let uncovered = across.iter().map(|value| inside - value);
            uncovered.sum::<f64>() / (inside - wall)
        })
        .collect();
    let roughness = roughness(&edges);
    assert!(roughness < 0.13, "{roughness} pixels");
    assert_no_complaints();
}

#[test]
fn a_line_thinner_than_a_pixel_does_not_vanish_and_goes_dark_with_the_light() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // How bright the line is over the wall, summed over the pixels across it.
    let mut line_at = |offset_pixels: f32, brightness: f32| {
        let picture = draw(&mut renderer, 1, |_| {
            let mut scene = plain_wall(offset_pixels, 0.1 * brightness);
            let size = (pixels_m(0.3), 2.0);
            scene
                .objects
                .push(flat_box(0.0, 0.0, size, 0.8 * brightness));
            scene
        });
        let row = row(&picture, HEIGHT / 2);
        let across = &row[WIDTH as usize / 2 - 20..WIDTH as usize / 2 + 20];
        across.iter().map(|value| value - row[20]).sum::<f64>()
    };
    let lines: Vec<_> = (0..64)
        .map(|frame| line_at(0.05 * frame as f32, 1.0))
        .collect();
    let (faintest, strongest) = least_and_most(&lines[32..]);
    let darkened: Vec<_> = (0..3).map(|_| line_at(3.2, 0.1)).collect();
    let darkened = darkened[2];
    assert!(faintest > strongest * 0.2, "{faintest} of {strongest}");
    assert!(darkened < strongest * 0.5, "{darkened} of {strongest}");
    assert_no_complaints();
}

#[test]
fn slanted_lines_do_not_flicker_before_a_still_camera() {
    const VISIBLE_CHANGE: u8 = 12;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = plain_wall(0.0, 0.1);
    scene
        .objects
        .extend([5.0, 17.0, 35.0, 86.0].map(|slant_deg| {
            let mut line = flat_box(0.0, 0.0, (pixels_m(1.5), 2.0), 0.8);
            line.placement.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 0.0, slant_deg));
            line
        }));
    let settled = draw(&mut renderer, 49, |_| scene.clone());
    let mut darkest = settled.rgba8.clone();
    let mut brightest = settled.rgba8;
    for _ in 0..15 {
        let picture = draw(&mut renderer, 1, |_| scene.clone());
        for (at, &value) in picture.rgba8.iter().enumerate() {
            darkest[at] = darkest[at].min(value);
            brightest[at] = brightest[at].max(value);
        }
    }
    let changes = darkest.iter().zip(&brightest).step_by(4);
    let flickering = changes
        .filter(|(dark, bright)| *bright - *dark > VISIBLE_CHANGE)
        .count();
    assert!(flickering < 300, "{flickering} pixels");
    assert_no_complaints();
}

/// The mean red of each row of a sky that gets brighter toward the horizon.
fn dark_sky(renderer: &mut Renderer, mode: AntiAliasingMode, contrast: f32) -> Vec<f64> {
    let mut scene = RenderScene::default();
    scene.environment.sky_zenith_color = Vec3::splat(0.002);
    scene.environment.sky_horizon_color = Vec3::splat(0.02);
    scene.environment.ground_color = Vec3::splat(0.002);
    scene.camera.forward = Vec3::NEG_Z;
    let post = &mut scene.post_process;
    post.anti_aliasing = mode;
    post.auto_exposure_enabled = false;
    post.bloom.enabled = false;
    post.color_grading.enabled = true;
    post.color_grading.contrast = contrast;
    renderer.forget_last_frame();
    for _ in 0..2 {
        renderer.draw(&scene, &engine_assets(), (128, 256)).unwrap();
    }
    let picture = renderer.read_picture().unwrap();
    let mean_red = |row: &[u8]| {
        let red: Vec<_> = row.chunks(4).map(|pixel| f64::from(pixel[0])).collect();
        mean(&red)
    };
    picture.rgba8.chunks(128 * 4).map(mean_red).collect()
}

#[test]
fn dark_gradients_have_no_bands_and_are_not_cut_to_black() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for mode in [
        AntiAliasingMode::None,
        AntiAliasingMode::Fxaa,
        AntiAliasingMode::Taa,
    ] {
        let rows = dark_sky(&mut renderer, mode, 1.0);
        let (darkest, brightest) = least_and_most(&rows);
        let is_dark_gradient = darkest > 3.0 && brightest > darkest + 10.0 && brightest < 60.0;
        assert!(is_dark_gradient, "{mode:?}: {darkest} to {brightest}");
        // In a band, every pixel of a row has the same value.
        let bands = rows.iter().filter(|mean| mean.fract() == 0.0).count();
        assert!(bands < rows.len() / 10, "{mode:?}: {bands} rows");

        let more_contrast = dark_sky(&mut renderer, mode, 1.2);
        for (y, (row, contrasted)) in rows.iter().zip(&more_contrast).enumerate() {
            let is_darker = *contrasted > 0.2 * row && contrasted < row;
            assert!(is_darker, "{mode:?}, row {y}: {contrasted} from {row}");
        }
    }
    assert_no_complaints();
}

#[test]
fn the_sharpness_of_slanted_textures_changes_between_frames() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.camera.world_origin.y = 0.6;
    scene.camera.forward = Vec3::NEG_Z;
    let mut picture_with = |anisotropy| {
        scene.post_process.texture_max_anisotropy = anisotropy;
        let size = (WIDTH, HEIGHT);
        renderer.draw(&scene, &engine_assets(), size).unwrap();
        renderer.read_picture().unwrap()
    };
    let sharp = picture_with(8);
    assert_ne!(picture_with(1), sharp);
    assert_eq!(picture_with(8), sharp);
    assert_no_complaints();
}

/// Bright dots of a pixel and a half: six in each row, in front of `box_pixels` of a dark box.
fn bright_dots(box_pixels: f32) -> Vec<SceneObject> {
    let dot_m = pixels_m(1.5);
    let mut objects = vec![flat_box(0.0, 0.0, (pixels_m(box_pixels), 1.2), 0.05)];
    for row in 0..15 {
        let y_m = f64::from(pixels_m(6.0 * row as f32 - 42.0));
        for column in 0..6 {
            let mut dot = flat_box(7.0 * column as f32 - 17.5, 0.002, (dot_m, dot_m), 0.8);
            dot.placement.position.y = y_m;
            objects.push(dot);
        }
    }
    objects
}

#[test]
fn bright_dots_leave_no_copies_behind_a_moving_camera() {
    const STILL_FRAMES: u32 = 12;
    const MOVING_FRAMES: u32 = 11;
    const PIXELS_PER_FRAME: f32 = 9.0;
    const DOTS_PIXELS: f32 = 50.0;
    const VISIBLE_DIFFERENCE: f64 = 6.0;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // Before the sky or a far wall, the dots of hair stand alone and those of a thing lie on it.
    for box_pixels in [40.0, 1.0] {
        renderer.forget_last_frame();
        let camera_at = |frame: f32| PIXELS_PER_FRAME * (frame - STILL_FRAMES as f32).max(0.0);
        let picture = draw(&mut renderer, STILL_FRAMES + MOVING_FRAMES + 1, |frame| {
            let mut scene = plain_wall(camera_at(frame) - 60.0, 0.05);
            scene.objects[0].placement.position.z = -6.0;
            scene.objects.extend(bright_dots(box_pixels));
            scene
        });
        let dots_center = WIDTH as f32 / 2.0 + 60.0 - PIXELS_PER_FRAME * MOVING_FRAMES as f32;
        let uncovered = (dots_center + DOTS_PIXELS / 2.0) as usize;
        let copies: usize = (0..HEIGHT)
            .map(|y| {
                let row = row(&picture, y);
                let wall = row[row.len() - 1];
                let differs = |value: &&f64| (**value - wall).abs() > VISIBLE_DIFFERENCE;
                row[uncovered..].iter().filter(differs).count()
            })
            .sum();
        assert_eq!(copies, 0, "pixels behind {box_pixels} pixels of a box");
    }
    assert_no_complaints();
}
