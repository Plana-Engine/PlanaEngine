use std::f32::consts::TAU;
use std::sync::{Arc, OnceLock};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{SeaShoreArrival, SeaShoreHeader};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::sea_shore::SeaShoreMap;
use plana_core::math::{Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_platform::file_system::Access;
use plana_render::Renderer;
use plana_render::scene::{
    BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject, Sea, SeaPatch, SeaPoint,
    SeaShore, WaterContact, WaterStep,
};
use plana_render::settings::AntiAliasingMode;
use tempfile::TempDir;

use crate::pictures::{assert_no_complaints, engine_files, mean_luma, object, open_renderer};
use crate::post_process::assert_frames_look_like;

/// A sine wave.
fn patch(size_m: f32, height_m: f32, speed: f32, time_sec: f32, leaves_foam: bool) -> SeaPatch {
    let cells = SeaPatch::CELLS;
    let slope = Vec2::new(2.0, 3.0) * (TAU / size_m * height_m);
    let point = |cell: usize| {
        let (x, z) = (cell % cells, cell / cells);
        let turn = TAU / cells as f32 * (2 * x + 3 * z) as f32 - speed * time_sec;
        let (sin, cos) = turn.sin_cos();
        SeaPoint {
            offset_m: Vec3::new(0.5 * cos, sin, 0.5 * cos) * height_m,
            velocity_mps: Vec3::new(0.5 * sin, -cos, 0.5 * sin) * (height_m * speed),
            slope: slope * cos,
            foam: if leaves_foam {
                (sin - 0.8).max(0.0) * 3.0
            } else {
                0.0
            },
        }
    };
    SeaPatch {
        size_m,
        points: (0..cells * cells).map(point).collect(),
    }
}

/// No height leaves the water flat.
fn add_sea(scene: &mut RenderScene, level_y: f64, time_sec: f64, height_m: f32, yaw_radians: f32) {
    let time = time_sec as f32;
    scene.elapsed_sec = time;
    scene.sea = Some(Sea {
        time_sec,
        half_extents_xz_m: Vec2::new(200.0, 150.0),
        patches: [
            patch(31.0, height_m, 1.5, time, height_m > 0.0),
            patch(11.0, height_m * 0.3, 2.5, time, false),
            patch(3.7, height_m * 0.09, 3.5, time, false),
        ],
        shore: None,
    });
    let placement = Placement {
        position: WorldPosition::new(0.5, level_y, 1.0),
        rotation: Quat::from_axis_angle(Vec3::Y, yaw_radians),
        ..Placement::default()
    };
    let mut water = SceneObject::new(20, ObjectShape::Sea, placement);
    let material = StringId::new("engine://materials/water/sea.material.json");
    water.material = Some(material);
    water.cast_shadows = false;
    scene.objects.push(water);
}

/// It climbs toward -z.
fn beach() -> Arc<SeaShoreMap> {
    const SLOPE: f32 = 0.12;
    static BEACH: OnceLock<Arc<SeaShoreMap>> = OnceLock::new();
    let make = || {
        let header = SeaShoreHeader {
            cell_count_x: 48,
            cell_count_z: 64,
            cell_size_m: 0.5,
            min_x_m: -12.0,
            min_z_m: -16.0,
            level_count: 2,
            lowest_level_m: 0.3,
            level_step_m: 0.5,
        };
        let rows = || {
            let z_m = |row: u32| header.min_z_m + header.cell_size_m * (row as f32 + 0.5);
            let of_row = move |row| std::iter::repeat_n(z_m(row), header.cell_count_x as usize);
            (0..header.cell_count_z).flat_map(of_row)
        };
        let arrivals_at = |level: u32| {
            let shore_z_m = -(header.level_step_m * level as f32) / SLOPE;
            rows().map(move |z_m| SeaShoreArrival {
                time_sec: -(z_m - shore_z_m).max(0.0) / 1.5,
                travel_x: 0.2,
                travel_z: -0.9,
                beach_slope: SLOPE,
            })
        };
        Arc::new(SeaShoreMap {
            header,
            ground_heights_m: rows().map(|z_m| 0.3 - SLOPE * z_m).collect(),
            arrivals: (0..header.level_count).flat_map(arrivals_at).collect(),
        })
    };
    BEACH.get_or_init(make).clone()
}

fn add_beach(scene: &mut RenderScene) {
    let turned = Quat::from_axis_angle(Vec3::Y, 0.1);
    let sea = scene.sea.as_mut().unwrap();
    sea.shore = Some(SeaShore {
        map: beach(),
        position: WorldPosition::default(),
        rotation: turned,
        wave_height_m: 0.3,
        wave_period_sec: 4.0,
    });
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Plane,
        checker: false,
    };
    let placement = Placement {
        position: WorldPosition::new(0.0, 0.3, 0.0),
        rotation: turned * Quat::from_axis_angle(Vec3::X, 0.12_f32.atan()),
        scale: Vec3::new(24.0, 1.0, 24.0),
    };
    let mut sand = SceneObject::new(21, shape, placement);
    sand.tint_color = Vec4::new(0.8, 0.7, 0.5, 1.0);
    scene.objects.push(sand);
}

/// Something round moves through still water, 15 steps in each frame.
fn touch_water(scene: &mut RenderScene, frame: u32, level_y: f64) {
    let step = |index: u32| WaterStep {
        tick: u64::from(index) + 1,
        delta_sec: 1.0 / 60.0,
        contacts: if index < 40 {
            vec![WaterContact {
                center: WorldPosition::new(-1.0 + 0.02 * f64::from(index), level_y, 1.4),
                moved_m: Vec3::new(0.02, if index < 3 { -0.05 } else { 0.0 }, 0.0),
                water_velocity_mps: Vec3::new(0.0, 0.0, 0.3),
                surface_y: level_y,
                half_width_m: 0.2,
                half_height_m: 0.2,
            }]
        } else {
            Vec::new()
        },
    };
    scene.water_steps = (15 * frame..15 * (frame + 1)).map(step).collect();
}

/// In one test, as building the shader of water takes a CPU a minute.
#[test]
fn water_has_waves_runs_up_a_beach_and_shows_what_moves_through_it() {
    assert_frames_look_like([
        ("sea", 4, |scene, frame| {
            scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
            add_sea(scene, 0.3, 5.0 + f64::from(frame) / 60.0, 0.15, 0.3);
        }),
        ("sea_to_the_horizon", 2, |scene, frame| {
            add_sea(scene, 0.3, 9.0 + f64::from(frame), 0.3, -0.8);
            scene.camera.world_origin = WorldPosition::new(40.0, 3.0, 30.0);
            scene.camera.forward = Vec3::new(1.0, -0.1, -0.4).normalize();
        }),
        ("beach", 3, |scene, frame| {
            add_sea(scene, 0.5, 100.0 + 0.1 * f64::from(frame), 0.05, 0.3);
            add_beach(scene);
            scene.camera.world_origin = WorldPosition::new(0.0, 2.2, 4.0);
        }),
        ("water_ripples", 3, |scene, frame| {
            add_sea(scene, 0.3, 0.0, 0.0, 0.3);
            touch_water(scene, frame, 0.3);
            scene.camera.world_origin = WorldPosition::new(0.1 * f64::from(frame), 1.6, 3.6);
        }),
    ]);
}

/// Glows where the water is not flat, so that a test sees waves and nothing else.
const RIPPLE_SHADER: &str = r"import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        const float2 Slope = Input.Ripples.Slope(Input.CameraRelativePosition.xz);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.Ao = 0.0;
        Out.EmissiveNits = length(Slope) > 0.004 ? 550000.0 : 0.0;
        return Out;
    }
};
";

/// Water that waves run through, seen from above around the origin.
struct Pool {
    scene: RenderScene,
    assets: AssetManager,
    _material: Lease<Material>,
    tick: u64,
    _shaders: TempDir,
}

impl Pool {
    fn new() -> Self {
        const MATERIAL: &str = "game://materials/ripples";
        let shaders = tempfile::tempdir().unwrap();
        std::fs::write(shaders.path().join("Ripples.slang"), RIPPLE_SHADER).unwrap();
        let mut files = engine_files();
        files.mount_folder("game", shaders.path(), 0, Access::ReadOnly);
        let assets = AssetManager::new(Arc::new(files));
        let material = Material {
            custom_shader: Some("game://Ripples.slang".to_owned()),
            ..Material::default()
        };
        let material = assets.add_made(MATERIAL, material);

        let mut scene = RenderScene::default();
        scene.environment.sky_intensity = 0.0;
        scene.post_process.anti_aliasing = AntiAliasingMode::None;
        scene.post_process.auto_exposure_enabled = false;
        scene.post_process.bloom.enabled = false;
        scene.camera.world_origin = WorldPosition::new(0.0, 3.0, 0.0);
        scene.camera.forward = Vec3::NEG_Y;
        scene.camera.up = Vec3::NEG_Z;
        scene.objects = vec![SceneObject {
            material: Some(StringId::new(MATERIAL)),
            ..object(1, BuiltinMesh::Box, WorldPosition::new(0.0, -0.5, 0.0))
        }];
        Self {
            scene,
            assets,
            _material: material,
            tick: 0,
            _shaders: shaders,
        }
    }

    /// How bright the middle is after so many ticks in which this touches the water.
    fn glow_after(
        &mut self,
        renderer: &mut Renderer,
        ticks: u32,
        contact: Option<&WaterContact>,
    ) -> f64 {
        const TICKS_PER_PICTURE: u32 = 30;
        for first in (0..ticks).step_by(TICKS_PER_PICTURE as usize) {
            let steps = (first..ticks.min(first + TICKS_PER_PICTURE)).map(|_| {
                self.tick += 1;
                WaterStep {
                    tick: self.tick,
                    delta_sec: 1.0 / 60.0,
                    contacts: contact.copied().into_iter().collect(),
                }
            });
            self.scene.water_steps = steps.collect();
            renderer.draw(&self.scene, &self.assets, (64, 64)).unwrap();
        }
        mean_luma(&renderer.read_picture().unwrap(), 28..36, 28..36)
    }
}

/// Something round, 2 m beside the middle.
fn body(moved_m: Vec3, water_velocity_mps: Vec3) -> WaterContact {
    WaterContact {
        center: WorldPosition::new(2.0, 0.2, 0.0),
        moved_m,
        water_velocity_mps,
        surface_y: 0.0,
        half_width_m: 0.4,
        half_height_m: 0.4,
    }
}

#[test]
fn waves_run_out_from_what_touches_the_water_and_die_out() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut pool = Pool::new();
    let still = pool.glow_after(&mut renderer, 1, None);
    assert!(still < 0.01, "{still}");
    let falls = body(Vec3::new(0.0, -0.05, 0.0), Vec3::ZERO);
    let soon = pool.glow_after(&mut renderer, 6, Some(&falls));
    assert!(soon < 0.01, "{soon} before the waves can be there");
    let looks: Vec<f64> = (0..8)
        .map(|_| pool.glow_after(&mut renderer, 15, None))
        .collect();
    assert!(looks.iter().any(|&glow| glow > 0.2), "{looks:?}");
    let later = pool.glow_after(&mut renderer, 840, None);
    assert!(later < 0.01, "{later}");

    // Something stands in a river that runs faster than waves do.
    let mut glow_in_river = |toward_middle_mps: f32| {
        let flow = Vec3::new(-toward_middle_mps, 0.0, 0.0);
        let stands = body(flow * (-1.0 / 60.0), flow);
        let glow = pool.glow_after(&mut renderer, 150, Some(&stands));
        pool.glow_after(&mut renderer, 840, None);
        glow
    };
    let downstream = glow_in_river(1.5);
    assert!(downstream > 0.1, "{downstream}");
    let upstream = glow_in_river(-1.5);
    assert!(upstream < 0.01, "{upstream}");
    assert_no_complaints();
}

#[test]
fn a_sea_with_a_negative_size_is_no_sea() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = RenderScene::default();
    add_sea(&mut scene, 0.0, 1.0, 0.1, 0.0);
    if let Some(sea) = &mut scene.sea {
        sea.half_extents_xz_m = Vec2::new(-200.0, 200.0);
    }
    let drawn = renderer.draw(
        &scene,
        &AssetManager::new(Arc::new(engine_files())),
        (64, 64),
    );
    assert!(drawn.is_ok(), "{:?}", drawn.err());
}
