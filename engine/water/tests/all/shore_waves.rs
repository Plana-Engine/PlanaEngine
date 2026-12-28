use plana_cooker::sea_shore::{SeaShoreDescription, bake_sea_shore};
use plana_core::asset_path::{ParticleEffectPath, SeaShorePath};
use plana_core::math::{Vec2, Vec3};
use plana_water::components::{Sea, SeaShore, WaterSpray};
use plana_water::sea_waves::SeaWaves;
use plana_water::shore_waves::find_shore_water;
use plana_water::spray::{WaterSpraySource, WaterSpraySources};
use plana_world::components::Camera;
use plana_world::world_systems::ActiveCamera;

use crate::{ContentFolder, Game, quad, triangles_model};

const BEACH_SLOPE: f32 = 0.05;

/// Falls toward +z and meets a sea of height 0 at z = 0.
fn beach() -> [Vec3; 6] {
    let corner = |x: f32, z: f32| Vec3::new(x, -z * BEACH_SLOPE, z);
    quad([
        corner(0.0, -20.0),
        corner(0.0, 180.0),
        corner(60.0, 180.0),
        corner(60.0, -20.0),
    ])
}

#[test]
fn waves_run_up_a_beach_and_back_one_after_the_other() {
    let description = SeaShoreDescription {
        terrain: "game://models/beach.gltf".to_owned(),
        cell_size_m: 0.5,
        wave_direction_xz: Vec2::new(0.0, -1.0),
        lowest_level_m: 0.0,
        highest_level_m: 0.5,
        level_step_m: 0.5,
    };
    let map = bake_sea_shore(&description, &beach()).unwrap();
    let waves = SeaWaves::new(&Sea::default()).shore_waves();
    assert!(waves.height_m > 0.3 && waves.height_m < 0.8);
    let find = |z: f32, time_sec: f64| {
        find_shore_water(&map, waves, Vec2::new(30.0, z), 0.0, time_sec).unwrap()
    };
    let run_up_m = |time_sec: f64| find(-1.5, time_sec).run_up_m;
    const STEPS: u32 = 600;
    let mut run_ups = 0;
    let mut highest_m = 0.0_f32;
    let mut was_rising = false;
    for step in 0..STEPS {
        let time_sec = 100.0 + 0.1 * f64::from(step);
        let rising = run_up_m(time_sec + 0.1) > run_up_m(time_sec);
        run_ups += u32::from(rising && !was_rising);
        was_rising = rising;
        assert!(!find(-18.0, time_sec).is_wet());
        let shallow = find(20.0, time_sec);
        assert!(shallow.height_m <= 0.8 * shallow.depth_m);
        highest_m = highest_m.max(shallow.height_m);
        // Without a jump from one moment to the next, also where a wave leaves the ones that are summed.
        let next_m = find(20.0, time_sec + 0.001).height_m;
        assert!((next_m - shallow.height_m).abs() < 0.05);
        assert!((run_up_m(time_sec + 0.001) - run_up_m(time_sec)).abs() < 0.05);
    }
    let waves_in_time = 0.1 * STEPS as f32 / waves.period_sec;
    let share = run_ups as f32 / waves_in_time;
    assert!(share > 0.5 && share < 1.5, "{share}");
    assert!(highest_m > 0.3);
}

/// How many times spray rose in ten seconds. Each time it is over breaking water near the camera.
fn count_raised(game: &mut Game, viewer: [f64; 3]) -> usize {
    let mut raised = 0;
    let mut before = [None; 24];
    for _ in 0..600 {
        game.tick(1);
        let spray = game.world.resource::<WaterSpraySources>().unwrap();
        for (
            WaterSpraySource {
                position,
                direction,
                left_sec,
                ..
            },
            before,
        ) in spray.sources.iter().zip(&mut before)
        {
            if *left_sec <= 0.0 || before.replace(*position) == Some(*position) {
                continue;
            }
            raised += 1;
            // The spray rose where the water was in this tick.
            assert!(direction.y > 0.0);
            assert!((position.x - viewer[0]).hypot(position.z - viewer[2]) < 46.0);
            assert!(game.water_at(*position).breaking > 0.0);
        }
    }
    raised
}

#[test]
fn spray_flies_up_only_where_waves_break_on_the_beach_near_the_camera() {
    let content = ContentFolder::new();
    // A cooked model faces the other way than its glTF.
    let corners = beach().map(|corner| Vec3::new(-corner.x, corner.y, -corner.z));
    content.cook(
        "beach.glb",
        triangles_model(&corners),
        "game://models/beach.gltf",
    );
    let shore = r#"{"terrain": "game://models/beach.gltf", "cell_size_m": 0.5, "wave_direction_xz": [0, -1],
        "lowest_level_m": 0.0, "highest_level_m": 0.5}"#;
    content.cook("beach.shore.json", shore, "game://water/beach.shore.json");
    let mut game = Game::with_content(&content);
    let sea = game.spawn("Sea", [0.0; 3], Sea::default());
    let shore = SeaShorePath::new("game://water/beach.shore.json");
    game.spawn("Beach", [0.0; 3], SeaShore { shore: Some(shore) });
    let viewer = [30.0, 2.0, 5.0];
    game.spawn("Camera", viewer, Camera::default());
    game.tick(1);
    assert!(game.world.update_active_camera().is_some());
    assert!(
        game.world
            .resource::<ActiveCamera>()
            .unwrap()
            .entity
            .is_some()
    );

    assert_eq!(count_raised(&mut game, viewer), 0);
    let effect = ParticleEffectPath::new("engine://particles/wave_spray.particle.json");
    game.world.insert(
        sea,
        WaterSpray {
            effect: Some(effect),
        },
    );
    let raised = count_raised(&mut game, viewer);
    assert!(raised > 20, "{raised}");
}
