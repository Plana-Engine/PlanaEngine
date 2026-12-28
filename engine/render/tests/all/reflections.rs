//! What a shiny floor under a black sky shows of a thin glowing wall far behind it.

use std::ops::Range;

use plana_asset::format::{AlphaMode, MaterialRecord};
use plana_core::math::{Vec3, WorldPosition};
use plana_render::Picture;
use plana_render::scene::{LocalLight, LocalLightShape, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};

use crate::pictures::{
    MadeMaterial, assert_looks_like, assert_no_complaints, engine_assets, open_renderer,
};

struct MirrorFloor {
    roughness: f32,
    /// Below 1 the floor is a pane of glass over the black sky.
    opacity: f32,
    wall_height_m: f32,
    wall_width_m: f32,
    wall_glow: f32,
    quality: ScreenReflectionQuality,
    anti_aliasing: AntiAliasingMode,
    /// The floor left of this has another roughness: black and too rough to trace at 1, a dull metal below.
    rough_left_of_m: f32,
    left_roughness: f32,
    camera_forward: Vec3,
    /// Glass in front of the wall that glows this much, if it does.
    pane_glow: f32,
    /// A bulb close in front of the wall that glows this much, if it does. It is the mesh of a light.
    bulb_glow: f32,
    /// Bars of the mirror material above the floor, along the view and three widths apart, if they have a width.
    bar_width_m: f32,
    /// How far the camera walks to the right in each of the frames before the picture.
    camera_step_m: f64,
}

impl Default for MirrorFloor {
    fn default() -> Self {
        Self {
            roughness: 0.0,
            opacity: 1.0,
            wall_height_m: 8.0,
            wall_width_m: 40.0,
            wall_glow: 0.5,
            quality: ScreenReflectionQuality::Medium,
            anti_aliasing: AntiAliasingMode::Taa,
            rough_left_of_m: -20.0,
            left_roughness: 1.0,
            camera_forward: Vec3::NEG_Z,
            pane_glow: 0.0,
            bulb_glow: 0.0,
            bar_width_m: 0.0,
            camera_step_m: 0.0,
        }
    }
}

struct Pictures {
    walking: Picture,
    /// The same view after the camera has stood still.
    held: Picture,
}

impl MirrorFloor {
    fn scene(&self, [mirror, rough, glow, pane, bulb]: &[MadeMaterial; 5]) -> RenderScene {
        let mut scene = RenderScene::default();
        scene.camera.forward = self.camera_forward;
        scene.camera.aspect_ratio = 320.0 / 240.0;
        scene.environment.sky_intensity = 0.0;
        let post = &mut scene.post_process;
        post.auto_exposure_enabled = false;
        post.anti_aliasing = self.anti_aliasing;
        post.screen_reflections.quality = self.quality;
        let slab = |x: f32, material: &MadeMaterial| {
            let center = WorldPosition::new(f64::from(x), -0.05, 0.0);
            material.solid_box(center, Vec3::new(40.0, 0.1, 40.0))
        };
        let wall = glow.solid_box(
            WorldPosition::new(0.0, f64::from(self.wall_height_m) * 0.5, -10.0),
            Vec3::new(self.wall_width_m, self.wall_height_m, 0.02),
        );
        scene.objects = vec![
            slab(self.rough_left_of_m + 20.0, mirror),
            slab(self.rough_left_of_m - 20.0, rough),
            wall,
        ];
        if self.pane_glow > 0.0 {
            let center = WorldPosition::new(0.0, f64::from(self.wall_height_m) * 0.5, -9.95);
            let size = Vec3::new(self.wall_width_m, self.wall_height_m, 0.02);
            scene.objects.push(pane.solid_box(center, size));
        }
        if self.bulb_glow > 0.0 {
            let center = WorldPosition::new(0.0, 1.5, -9.8);
            scene.objects.push(SceneObject {
                source_of_light: Some(0),
                ..bulb.solid_box(center, Vec3::splat(0.3))
            });
            // It lights nothing, so all light on the floor is reflected.
            scene.local_lights.push(LocalLight {
                intensity: 0.0,
                source_area_m2: 0.54,
                ..LocalLight::new(LocalLightShape::Point, center)
            });
        }
        if self.bar_width_m > 0.0 {
            scene.objects.extend((-40..=40).map(|bar| {
                let x = bar as f32 * self.bar_width_m * 4.0;
                let center = WorldPosition::new(f64::from(x), 0.3, 0.0);
                let size = Vec3::new(self.bar_width_m, 0.01, 8.0);
                mirror.solid_box(center, size)
            }));
        }
        scene
    }

    fn draw(&self) -> Option<Pictures> {
        const FRAME_COUNT: u32 = 20;
        let mut renderer = open_renderer()?;
        let assets = engine_assets();
        let mirror = MaterialRecord {
            base_color: [1.0, 1.0, 1.0, self.opacity],
            metallic: 1.0,
            roughness: self.roughness,
            alpha_mode: if self.opacity < 1.0 {
                AlphaMode::Blend
            } else {
                AlphaMode::Opaque
            },
            ..Default::default()
        };
        let white = if self.left_roughness < 1.0 { 1.0 } else { 0.0 };
        let rough = MaterialRecord {
            base_color: [white, white, white, 1.0],
            metallic: white,
            roughness: self.left_roughness,
            ..Default::default()
        };
        let glow = MaterialRecord {
            base_color: [0.0, 0.0, 0.0, 1.0],
            emissive_nits: [self.wall_glow, 0.0, 0.0],
            ..Default::default()
        };
        let pane = MaterialRecord {
            base_color: [0.0, 0.0, 0.0, 0.5],
            roughness: 0.2,
            alpha_mode: AlphaMode::Blend,
            emissive_nits: [self.pane_glow, 0.0, 0.0],
            ..Default::default()
        };
        let bulb = MaterialRecord {
            emissive_nits: [self.bulb_glow, 0.0, 0.0],
            ..glow
        };
        let materials =
            [mirror, rough, glow, pane, bulb].map(|record| MadeMaterial::new(&assets, record));

        let mut scene = self.scene(&materials);
        let mut draw_frames = |frames_left: Range<u32>| {
            for frames_left in frames_left.rev() {
                let x = -self.camera_step_m * f64::from(frames_left);
                scene.camera.world_origin = WorldPosition::new(x, 1.5, 4.0);
                renderer.draw(&scene, &assets, (320, 240)).unwrap();
            }
            renderer.read_picture().unwrap()
        };
        let walking = draw_frames(0..FRAME_COUNT);
        let held = {
            let mut held = None;
            for _ in 0..FRAME_COUNT {
                held = Some(draw_frames(0..1));
            }
            held.unwrap()
        };
        assert_no_complaints();
        Some(Pictures { walking, held })
    }
}

fn red_at(picture: &Picture, x: u32, y: u32) -> f64 {
    f64::from(picture.rgba8[((y * picture.width + x) * 4) as usize])
}

/// The middle of the floor, away from the fade at the border of the picture.
fn floor_pixels(picture: &Picture) -> impl Iterator<Item = (u32, u32)> {
    let (width, height) = (picture.width, picture.height);
    let rows = height * 5 / 8..height * 7 / 8;
    rows.flat_map(move |y| (width / 4..width * 3 / 4).map(move |x| (x, y)))
}

/// The darkest and the brightest.
fn floor_red(picture: &Picture) -> (f64, f64) {
    let reds = floor_pixels(picture).map(|(x, y)| red_at(picture, x, y));
    reds.fold((255.0, 0.0), |(darkest, brightest), red| {
        (red.min(darkest), red.max(brightest))
    })
}

fn mean_floor_red(picture: &Picture) -> f64 {
    let reds = floor_pixels(picture).map(|(x, y)| red_at(picture, x, y));
    reds.sum::<f64>() / floor_pixels(picture).count() as f64
}

/// How much the light changes from pixel to pixel along bars that run up the picture, as a share of that light.
fn grain_along_bars(picture: &Picture) -> f64 {
    let change = |(x, y)| {
        let neighbours = red_at(picture, x, y - 1) + red_at(picture, x, y + 1);
        (red_at(picture, x, y) - neighbours * 0.5).abs()
    };
    let changes = floor_pixels(picture).map(change);
    changes.sum::<f64>() / floor_pixels(picture).count() as f64 / mean_floor_red(picture)
}

/// Nothing when reflections can only show what the picture does.
fn draw_with_rays(floor: &MirrorFloor) -> Option<Picture> {
    let traces_rays = open_renderer()?.traces_rays();
    traces_rays
        .then(|| floor.draw())?
        .map(|pictures| pictures.walking)
}

/// The camera looks down at the floor, so the high wall is outside the picture.
fn floor_seen_from_above() -> MirrorFloor {
    MirrorFloor {
        camera_forward: Vec3::new(0.0, -1.0, -1.0).normalize(),
        wall_height_m: 80.0,
        quality: ScreenReflectionQuality::High,
        ..Default::default()
    }
}

/// How much a pixel of the floor differs from the mean of its neighbours, as a share of the light on the floor.
fn floor_grain(picture: &Picture) -> f64 {
    const REACH: u32 = 3;
    let side = f64::from(2 * REACH + 1);
    let mut difference = 0.0;
    let mut light = 0.0;
    for (x, y) in floor_pixels(picture) {
        let around = (y - REACH..=y + REACH)
            .flat_map(|y| (x - REACH..=x + REACH).map(move |x| red_at(picture, x, y)))
            .sum::<f64>();
        let red = red_at(picture, x, y);
        difference += (red - around / (side * side)).abs();
        light += red;
    }
    difference / light
}

#[test]
fn every_pixel_of_a_mirror_reflects_the_wall_that_it_faces() {
    // One step along the ray is much longer than the wall is thick.
    let Some(pictures) = MirrorFloor::default().draw() else {
        return;
    };
    let picture = &pictures.walking;
    let wall = red_at(picture, picture.width / 2, picture.height / 4);
    let (darkest, _) = floor_red(picture);
    assert!(wall > 100.0);
    assert!(darkest > wall * 0.9, "{darkest} of {wall}");
}

#[test]
fn nothing_is_reflected_without_the_frames_before_or_when_it_is_off() {
    let without = [
        MirrorFloor {
            anti_aliasing: AntiAliasingMode::Fxaa,
            ..Default::default()
        },
        MirrorFloor {
            quality: ScreenReflectionQuality::Off,
            ..Default::default()
        },
    ];
    for floor in without {
        let Some(pictures) = floor.draw() else {
            return;
        };
        let (_, brightest) = floor_red(&pictures.walking);
        assert!(brightest < 30.0, "{brightest}");
    }
}

#[test]
fn a_rough_floor_spreads_a_small_bright_light_smoothly() {
    // Only a few rays of each pixel find so small a light, and each of them is very bright.
    let floor = MirrorFloor {
        roughness: 0.4,
        wall_height_m: 3.0,
        wall_width_m: 0.3,
        wall_glow: 20.0,
        ..Default::default()
    };
    let Some(pictures) = floor.draw() else {
        return;
    };
    let (_, brightest) = floor_red(&pictures.walking);
    let grain = floor_grain(&pictures.walking);
    assert!(brightest > 20.0, "{brightest}");
    assert!(grain < 0.05, "{grain}");
}

#[test]
fn a_reflection_beside_a_rough_floor_keeps_its_light_while_the_camera_walks() {
    const LIT: f64 = 100.0;
    let floor = MirrorFloor {
        roughness: 0.2,
        quality: ScreenReflectionQuality::High,
        rough_left_of_m: -0.3,
        camera_step_m: 0.05,
        ..Default::default()
    };
    let Some(Pictures { walking, held }) = floor.draw() else {
        return;
    };
    let is_lit = |x, y| red_at(&held, x, y) > LIT;
    // Two pixels away from any dark one.
    let lit = floor_pixels(&held).filter(|&(x, y)| is_lit(x - 2, y) && is_lit(x, y));
    let kept = lit.map(|(x, y)| red_at(&walking, x, y) / red_at(&held, x, y));
    let least = kept.reduce(f64::min).expect("a part of the floor is lit");
    assert!(least > 0.85, "{least}");
}

#[test]
fn a_dark_puddle_beside_a_bright_rough_road_has_no_line_at_its_shore() {
    const DARK: f64 = 12.0;
    // The water at the shore mirrors the black sky beside the wall, and the road blurs the light of the wall.
    let floor = MirrorFloor {
        roughness: 0.045,
        wall_width_m: 2.0,
        wall_glow: 20.0,
        quality: ScreenReflectionQuality::High,
        rough_left_of_m: -1.2,
        left_roughness: 0.5,
        camera_step_m: 0.02,
        ..Default::default()
    };
    let Some(Pictures { walking, held }) = floor.draw() else {
        return;
    };
    let rows = held.height * 5 / 8..held.height * 7 / 8;
    let shore = rows
        .flat_map(|y| (4..held.width - 4).map(move |x| (x, y)))
        .filter(|&(x, y)| red_at(&held, x, y) < DARK && red_at(&held, x - 4, y) >= DARK);
    let gained: Vec<f64> = shore
        .map(|(x, y)| red_at(&walking, x, y) - red_at(&held, x, y))
        .collect();
    assert_ne!(gained, []);
    let mean = gained.iter().sum::<f64>() / gained.len() as f64;
    assert!(mean < 3.0, "{mean}");
}

#[test]
fn glass_reflects_as_much_light_as_an_opaque_surface() {
    let floor = |opacity| MirrorFloor {
        roughness: 0.2,
        opacity,
        quality: ScreenReflectionQuality::High,
        ..Default::default()
    };
    let (Some(opaque), Some(glass)) = (floor(1.0).draw(), floor(0.35).draw()) else {
        return;
    };
    let opaque = floor_red(&opaque.walking);
    let glass = floor_red(&glass.walking);
    assert!(opaque.0 > 100.0, "{opaque:?}");
    assert!(glass.0 > opaque.0 * 0.9, "{glass:?} of {opaque:?}");
    assert!(glass.1 < opaque.1 * 1.1, "{glass:?} of {opaque:?}");
}

#[test]
fn glass_shows_the_reflections_of_the_front_pane() {
    let floor = MirrorFloor {
        roughness: 0.2,
        opacity: 0.35,
        wall_height_m: 2.0,
        wall_width_m: 6.0,
        quality: ScreenReflectionQuality::High,
        ..Default::default()
    };
    if let Some(picture) = draw_with_rays(&floor) {
        assert_looks_like(&picture, "glass_reflections.png");
    }
}

#[test]
fn rays_reflect_a_wall_outside_the_picture() {
    for roughness in [0.0, 0.2] {
        let floor = MirrorFloor {
            roughness,
            ..floor_seen_from_above()
        };
        let Some(picture) = draw_with_rays(&floor) else {
            return;
        };
        let (darkest, brightest) = floor_red(&picture);
        assert!(darkest > 100.0, "{darkest}");
        assert!(darkest > brightest * 0.9, "{darkest} of {brightest}");
    }
}

#[test]
fn a_rough_floor_reflects_a_wall_outside_the_picture_without_grain() {
    // The roughness is above the limit of the settings, where one pixel in four traces a ray.
    let floor = MirrorFloor {
        roughness: 0.7,
        ..floor_seen_from_above()
    };
    let Some(picture) = draw_with_rays(&floor) else {
        return;
    };
    let (darkest, _) = floor_red(&picture);
    let grain = floor_grain(&picture);
    assert!(darkest > 60.0, "{darkest}");
    assert!(grain < 0.05, "{grain}");
}

#[test]
fn a_wall_behind_a_glowing_pane_does_not_reflect_the_light_of_the_pane() {
    // Rays pass through glass and hit the black wall, while the picture shows the pane at the same place.
    let floor = MirrorFloor {
        roughness: 0.2,
        wall_glow: 0.0,
        pane_glow: 5.0,
        quality: ScreenReflectionQuality::High,
        ..Default::default()
    };
    let Some(picture) = draw_with_rays(&floor) else {
        return;
    };
    let pane = red_at(&picture, picture.width / 2, picture.height / 4);
    let (_, brightest) = floor_red(&picture);
    assert!(pane > 100.0, "{pane}");
    assert!(brightest < 10.0, "{brightest}");
}

#[test]
fn a_wall_behind_a_bulb_does_not_reflect_the_glow_that_the_picture_spreads_around_the_bulb() {
    // A few rays from beside the reflection of the bulb hit the black wall right next to it.
    let floor = MirrorFloor {
        roughness: 0.5,
        wall_glow: 0.0,
        bulb_glow: 2000.0,
        quality: ScreenReflectionQuality::High,
        ..Default::default()
    };
    let Some(picture) = draw_with_rays(&floor) else {
        return;
    };
    let beside = floor_pixels(&picture).filter(|(x, _)| x.abs_diff(picture.width / 2) >= 45);
    let brightest = beside
        .map(|(x, y)| red_at(&picture, x, y))
        .fold(0.0, f64::max);
    assert!(brightest < 30.0, "{brightest}");
}

/// A bar is about a pixel wide, so the other pixels of its two by two block show the floor below.
fn thin_bars() -> MirrorFloor {
    MirrorFloor {
        roughness: 0.7,
        bar_width_m: 0.006,
        rough_left_of_m: 20.0,
        ..floor_seen_from_above()
    }
}

#[test]
fn thin_rough_bars_reflect_as_much_light_as_a_rough_floor() {
    let bars = MirrorFloor {
        camera_step_m: 0.01,
        ..thin_bars()
    };
    let floor = MirrorFloor {
        bar_width_m: 0.0,
        rough_left_of_m: -20.0,
        ..bars
    };
    let (Some(floor), Some(bars)) = (draw_with_rays(&floor), draw_with_rays(&bars)) else {
        return;
    };
    // The bars cover a quarter of the picture.
    let share = mean_floor_red(&bars) / mean_floor_red(&floor);
    assert!(share > 0.22, "{share}");
}

#[test]
fn a_small_light_reflects_without_grain_in_thin_rough_bars() {
    // As the camera walks, a pixel shows a bar in one frame and the floor far below it in the next.
    let bars = MirrorFloor {
        wall_width_m: 6.0,
        camera_step_m: 0.003,
        ..thin_bars()
    };
    let Some(picture) = draw_with_rays(&bars) else {
        return;
    };
    let light = mean_floor_red(&picture);
    let grain = grain_along_bars(&picture);
    assert!(light > 5.0, "{light}");
    assert!(grain < 0.16, "{grain}");
}
