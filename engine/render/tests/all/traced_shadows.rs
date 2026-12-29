//! The camera looks straight down at a floor under a vertical sun or a panel. A plate above the camera covers the left
//! half of the view, so its edge throws a penumbra as wide as the light looks from the floor.

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{AlphaMode, MaterialRecord};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::camera::Projection;
use plana_render::scene::{
    LocalLight, LocalLightShape, ParticleEmitter, ParticleShape, ParticleSpawn, ParticleStep,
    RenderScene, SceneObject,
};
use plana_render::settings::{AntiAliasingMode, ToneMapOperator};
use plana_render::{Picture, Renderer};

use crate::particles::emitter;
use crate::pictures::{
    add_material, assert_no_complaints, engine_assets, mean_luma, open_renderer, solid_box,
};

const WIDTH: u32 = 320;
const HEIGHT: u32 = 240;
const WIDTH_M: f64 = 1.6;
const PLAIN: &str = "engine://test/plain";
const CUT_AWAY: &str = "engine://test/cut_away";
const GLOSSY: &str = "engine://test/glossy";
const PANEL_HEIGHT_M: f64 = 8.0;
const PANEL_WIDTH_M: f64 = 1.0;

fn caster(height_m: f64, material: &str) -> SceneObject {
    let center = WorldPosition::new(-10.0, height_m + 0.01, 0.0);
    solid_box(center, Vec3::new(20.0, 0.02, 40.0), material)
}

fn sunlit_floor() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 0.5, 0.0);
    scene.camera.forward = Vec3::NEG_Y;
    scene.camera.up = Vec3::NEG_Z;
    scene.camera.projection = Projection::Orthographic {
        height_m: WIDTH_M as f32 * HEIGHT as f32 / WIDTH as f32,
    };
    scene.direction_to_sun = Vec3::Y;
    scene.environment.sun_intensity = 2.0;
    let post = &mut scene.post_process;
    post.auto_exposure_enabled = false;
    // Between its dark and bright ends this one only shifts the light, so the picture still tells how much arrives.
    post.tone_mapper = ToneMapOperator::Neutral;
    post.ambient_occlusion.enabled = false;
    let center = WorldPosition::new(0.0, -0.05, 0.0);
    scene.objects = vec![solid_box(center, Vec3::new(40.0, 0.1, 40.0), PLAIN)];
    scene
}

/// Shines straight down.
fn panel(position: WorldPosition, half_size_m: Vec2, color: Vec3) -> LocalLight {
    let shape = LocalLightShape::Rect {
        half_size_m,
        two_sided: false,
    };
    LocalLight {
        direction: Vec3::NEG_Y,
        color,
        range_m: 60.0,
        cast_shadows: true,
        ..LocalLight::new(shape, position)
    }
}

/// Only a panel above the middle of the view lights the floor.
fn floor_under_panel() -> RenderScene {
    let mut scene = sunlit_floor();
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.0;
    let half_m = 0.5 * PANEL_WIDTH_M as f32;
    scene.local_lights.push(panel(
        WorldPosition::new(0.0, PANEL_HEIGHT_M, 0.0),
        Vec2::new(half_m, half_m),
        Vec3::splat(160.0),
    ));
    scene
}

struct Stage {
    assets: AssetManager,
    _materials: [Lease<Material>; 3],
}

impl Stage {
    fn new() -> Self {
        let assets = engine_assets();
        let cut_away = MaterialRecord {
            alpha_mode: AlphaMode::Mask,
            base_color: [1.0, 1.0, 1.0, 0.0],
            ..Default::default()
        };
        let glossy = MaterialRecord {
            roughness: 0.2,
            ..Default::default()
        };
        let materials = [
            (PLAIN, MaterialRecord::default()),
            (CUT_AWAY, cut_away),
            (GLOSSY, glossy),
        ];
        Self {
            _materials: materials.map(|(key, record)| add_material(&assets, key, record)),
            assets,
        }
    }

    fn draw(&self, renderer: &mut Renderer, scene: &RenderScene) -> Picture {
        self.draw_frames(renderer, scene, 48)
    }

    fn draw_frames(&self, renderer: &mut Renderer, scene: &RenderScene, count: u32) -> Picture {
        renderer.forget_last_frame();
        for _ in 0..count {
            renderer.draw(scene, &self.assets, (WIDTH, HEIGHT)).unwrap();
        }
        assert_no_complaints();
        renderer.read_picture().unwrap()
    }

    fn draw_columns(&self, renderer: &mut Renderer, scene: &RenderScene) -> Vec<f64> {
        columns(&self.draw(renderer, scene))
    }

    /// Of the ends of the picture, which need no smooth penumbra.
    fn shade_over_lit(&self, renderer: &mut Renderer, scene: &RenderScene) -> f64 {
        let (shade, lit) = ends(&columns(&self.draw_frames(renderer, scene, 8)));
        shade / lit
    }
}

/// The light of each column of the picture, from the left.
fn columns(picture: &Picture) -> Vec<f64> {
    let light = |x| mean_luma(picture, x..x + 1, 0..HEIGHT).powf(2.2);
    (0..WIDTH).map(light).collect()
}

fn mean(values: &[f64]) -> f64 {
    values.iter().sum::<f64>() / values.len() as f64
}

/// The left edge of the view lies in the shade of the caster and the right edge in the light.
fn ends(columns: &[f64]) -> (f64, f64) {
    (mean(&columns[..20]), mean(&columns[columns.len() - 20..]))
}

/// How far it is from where a tenth of the light arrives to where nine tenths do.
fn edge_width_m(columns: &[f64]) -> f64 {
    let (shade, lit) = ends(columns);
    assert!(lit > shade * 1.5, "{shade} {lit}");
    let is_between = |light: &&f64| (0.1..0.9).contains(&((*light - shade) / (lit - shade)));
    columns.iter().filter(is_between).count() as f64 * WIDTH_M / f64::from(WIDTH)
}

fn assert_about(width_m: f64, expected_m: f64) {
    let difference = (width_m - expected_m).abs();
    assert!(
        difference <= 0.2 * expected_m,
        "{width_m} m, not {expected_m} m"
    );
}

#[test]
fn the_edge_of_a_sun_shadow_is_as_wide_as_the_sun_looks_from_the_ground() {
    // Between a tenth and nine tenths of a disc lie 0.687 of its width.
    const EDGE_WIDTH_PER_M: f64 = 0.00925 * 0.687;
    let Some(mut renderer) = open_renderer().filter(|renderer| renderer.traces_rays()) else {
        return;
    };
    let stage = Stage::new();
    let mut width_under = |height_m| {
        let mut scene = sunlit_floor();
        scene.objects.push(caster(height_m, PLAIN));
        edge_width_m(&stage.draw_columns(&mut renderer, &scene))
    };
    let near = width_under(0.6);
    assert!(near <= 0.015, "{near} m");
    for height_m in [20.0, 60.0] {
        assert_about(width_under(height_m), height_m * EDGE_WIDTH_PER_M);
    }
}

#[test]
fn sun_shadows_leave_out_what_is_cut_away_and_what_casts_none() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let stage = Stage::new();
    for ray_traced in [true, false] {
        let mut shade_under = |caster| {
            let mut scene = sunlit_floor();
            scene.post_process.ray_traced_shadows = ray_traced;
            scene.objects.push(caster);
            stage.shade_over_lit(&mut renderer, &scene)
        };
        let unshadowed = SceneObject {
            cast_shadows: false,
            ..caster(5.0, PLAIN)
        };
        assert!(shade_under(caster(5.0, PLAIN)) < 0.6);
        assert!(shade_under(caster(5.0, CUT_AWAY)) > 0.98);
        assert!(shade_under(unshadowed) > 0.98);
    }
}

#[test]
fn particles_that_are_meshes_throw_a_sun_shadow_for_as_long_as_they_live() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let stage = Stage::new();
    for ray_traced in [true, false] {
        let mut scene = sunlit_floor();
        scene.post_process.ray_traced_shadows = ray_traced;
        // Each run of the loop has an emitter of its own, as the renderer keeps the particles of the last one.
        let key = 1 + u64::from(ray_traced);
        // The bottom of the block hangs above the camera, over the left half of the view.
        let origin = WorldPosition::new(-10.0, 15.0, 0.0);
        scene.particle_emitters = vec![ParticleEmitter {
            max_particles: 8,
            shape: ParticleShape::Mesh(MeshPath::from_text("engine://primitives/box")),
            lifetime_sec: Vec2::new(4.0, 4.0),
            size_m: Vec2::new(20.0, 20.0),
            ..emitter(key, origin)
        }];
        let block = ParticleSpawn {
            emitter_key: key,
            count: 1,
            seed: 0,
            origin,
            previous_origin: origin,
            axis: Vec3::Y,
        };
        scene.particle_frame = key * 1000;
        let mut shade_after = |delta_sec, spawns| {
            // The frames of one picture share this number, so only the first of them moves the particles.
            scene.particle_frame += 1;
            scene.particle_steps = vec![ParticleStep { delta_sec, spawns }];
            stage.shade_over_lit(&mut renderer, &scene)
        };
        assert!(shade_after(0.0, vec![]) > 0.98);
        assert!(shade_after(0.0, vec![block]) < 0.6);
        assert!(shade_after(5.0, vec![]) > 0.98);
    }
}

#[test]
fn without_rays_or_blended_frames_shadows_come_from_the_shadow_maps() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let stage = Stage::new();
    let scenes = [(sunlit_floor(), 5.0, 0.6), (floor_under_panel(), 2.0, 0.1)];
    for (mut scene, height_m, darkest) in scenes {
        scene.objects.push(caster(height_m, PLAIN));
        for (anti_aliasing, ray_traced) in [
            (AntiAliasingMode::Taa, false),
            (AntiAliasingMode::Fxaa, true),
        ] {
            scene.post_process.anti_aliasing = anti_aliasing;
            scene.post_process.ray_traced_shadows = ray_traced;
            let shade = stage.shade_over_lit(&mut renderer, &scene);
            assert!(shade < darkest, "{shade}");
        }
    }
}

#[test]
fn the_edge_of_a_sun_shadow_map_shows_no_steps_of_its_texels() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_floor();
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.environment.shadow_map_resolution = 256;
    let mut turned = caster(0.6, PLAIN);
    turned.placement.rotation = Quat::from_axis_angle(Vec3::Y, 0.2);
    scene.objects.push(turned);
    let picture = Stage::new().draw(&mut renderer, &scene);

    // Where each row reaches a tenth of the sun. On a straight edge these points lie on a line.
    let edge_x = |y: u32| {
        let light_at = |x: u32| mean_luma(&picture, x..x + 1, y..y + 1).powf(2.2);
        let shade = light_at(0);
        let threshold = shade + 0.1 * (light_at(WIDTH - 1) - shade);
        let x = (1..WIDTH).find(|&x| light_at(x) >= threshold).unwrap();
        let before = light_at(x - 1);
        f64::from(x - 1) + (threshold - before) / (light_at(x) - before)
    };
    let edge: Vec<f64> = (0..HEIGHT).map(edge_x).collect();
    let middle_x = mean(&edge);
    let from_middle = |y: usize| y as f64 - 0.5 * f64::from(HEIGHT - 1);
    let points = || edge.iter().enumerate();
    let slope = points()
        .map(|(y, x)| (x - middle_x) * from_middle(y))
        .sum::<f64>()
        / points().map(|(y, _)| from_middle(y).powi(2)).sum::<f64>();
    let squares: Vec<f64> = points()
        .map(|(y, x)| (x - middle_x - slope * from_middle(y)).powi(2))
        .collect();
    let off_line_pixels = mean(&squares).sqrt();
    assert!(off_line_pixels < 0.75, "{off_line_pixels}");
}

#[test]
fn the_edge_of_a_panels_shadow_is_as_wide_as_the_panel_looks_from_the_caster() {
    let Some(mut renderer) = open_renderer().filter(|renderer| renderer.traces_rays()) else {
        return;
    };
    let stage = Stage::new();
    for height_m in [0.6, 2.0] {
        let mut scene = floor_under_panel();
        scene.objects.push(caster(height_m, PLAIN));
        let width_m = edge_width_m(&stage.draw_columns(&mut renderer, &scene));
        // The light of a square panel grows evenly across the penumbra.
        let expected_m = 0.8 * PANEL_WIDTH_M * height_m / (PANEL_HEIGHT_M - height_m);
        assert_about(width_m, expected_m);
    }
}

#[test]
fn a_blocked_panel_leaves_neither_its_colour_nor_its_highlight() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let stage = Stage::new();
    for floor in [PLAIN, GLOSSY] {
        // The red panel is mirrored into the camera and has a plate in its way; the blue one lights the floor from the
        // side.
        let mut blocked = floor_under_panel();
        blocked.objects[0].material = Some(StringId::new(floor));
        let blue = panel(
            WorldPosition::new(6.0, 4.0, 0.0),
            Vec2::new(1.0, 1.0),
            Vec3::new(0.0, 0.0, 12.0),
        );
        let red = panel(
            WorldPosition::new(0.0, 4.0, 0.0),
            Vec2::new(0.3, 0.3),
            Vec3::new(12.0, 0.0, 0.0),
        );
        blocked.local_lights = vec![blue, red];
        let plate = Vec3::new(2.0, 0.02, 2.0);
        let center = WorldPosition::new(0.0, 3.0, 0.0);
        blocked.objects.push(solid_box(center, plate, PLAIN));
        let mut alone = blocked.clone();
        alone.local_lights.pop();
        let mut open = blocked.clone();
        open.objects.pop();

        let alone = stage.draw(&mut renderer, &alone);
        let mut difference = |scene| {
            let picture = stage.draw(&mut renderer, scene);
            let pairs = picture.rgba8.iter().zip(&alone.rgba8);
            let differences: Vec<f64> = pairs.map(|(a, b)| f64::from(a.abs_diff(*b))).collect();
            mean(&differences)
        };
        let from_blocked = difference(&blocked);
        let from_open = difference(&open);
        assert!(
            from_open > 10.0 * from_blocked,
            "{from_open} {from_blocked}"
        );
        assert!(from_blocked < 0.5, "{from_blocked}");
    }
}

#[test]
fn panel_shadows_leave_out_what_is_cut_away_what_casts_none_and_the_source_of_the_light() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let stage = Stage::new();
    for ray_traced in [true, false] {
        let mut shade_under = |caster: &SceneObject, source_area_m2| {
            let mut scene = floor_under_panel();
            scene.post_process.ray_traced_shadows = ray_traced;
            scene.local_lights[0].source_area_m2 = source_area_m2;
            scene.objects.push(caster.clone());
            stage.shade_over_lit(&mut renderer, &scene)
        };
        let unshadowed = SceneObject {
            cast_shadows: false,
            ..caster(2.0, PLAIN)
        };
        let glowing = SceneObject {
            source_of_light: Some(0),
            ..caster(2.0, PLAIN)
        };
        assert!(shade_under(&caster(2.0, PLAIN), 0.0) < 0.1);
        assert!(shade_under(&caster(2.0, CUT_AWAY), 0.0) > 0.98);
        assert!(shade_under(&unshadowed, 0.0) > 0.98);
        assert!(shade_under(&glowing, 1.0) > 0.98);
        assert!(shade_under(&glowing, 0.0) < 0.1);
    }
}
