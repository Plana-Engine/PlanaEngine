use std::f32::consts::TAU;
use std::sync::{Arc, OnceLock};

use plana_asset::format::{SeaShoreArrival, SeaShoreHeader};
use plana_asset::sea_shore::SeaShoreMap;
use plana_core::math::{Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::scene::{
    BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject, Sea, SeaPatch, SeaPoint,
    SeaShore, WaterContact, WaterStep,
};
use plana_render::settings::AntiAliasingMode;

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
        rotation: Quat::from_axis_angle(Vec3::UP, yaw_radians),
        ..Placement::default()
    };
    let mut water = SceneObject::new(20, ObjectShape::Sea, placement);
    let material = StringId::new("engine://materials/water/sea.material.json");
    water.material = Some(material);
    water.wait_for_assets = true;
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
    let turned = Quat::from_axis_angle(Vec3::UP, 0.1);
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
        rotation: turned * Quat::from_axis_angle(Vec3::RIGHT, 0.12_f32.atan()),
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
