//! The sea of a running game is drawn at the height at which it carries things.

use plana_asset::format::{AlphaMode, MaterialRecord};
use plana_asset::material::Material;
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_cooker::sea_shore::cook_sea_shore_file;
use plana_core::asset_path::{MaterialPath, SeaShorePath};
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_platform::platform::PlatformMode;
use plana_runtime::config::HeadlessClock;
use plana_water::components::{Sea, SeaShore};
use plana_water::water_at::Waters;
use plana_world::components::{Camera, Exposure, Transform};
use plana_world::entity::EntityId;

use crate::arena::Disk;
use crate::graphics::open_with;

const WATER: &str = "game://materials/height";
const SHORE: &str = "game://water/beach.shore.json";

/// The higher the water, the brighter it is.
const HEIGHT_SHADER: &str = r"import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.DielectricF0 = float3(0.0, 0.0, 0.0);
        Out.Ao = 0.0;
        Out.EmissiveNits = (Input.CameraRelativePosition.y - Input.Sea.LevelY + 1.5) * 3000.0;
        return Out;
    }
};
";

/// Falls toward +z and is 1.6 m under a sea 0.4 m below its origin where the test looks.
fn cook_beach(disk: &Disk) {
    // A cooked model faces the other way than its glTF.
    let corner = |x: f32, z: f32| Vec3::new(-x, -2.0 - 0.05 * z, -z);
    let [near_left, far_left, far_right, near_right] = [
        corner(-40.0, -80.0),
        corner(-40.0, 120.0),
        corner(40.0, 120.0),
        corner(40.0, -80.0),
    ];
    let corners = [
        near_left, far_left, far_right, near_left, far_right, near_right,
    ];
    let bytes: Vec<u8> = corners
        .iter()
        .flat_map(Vec3::to_array)
        .flat_map(f32::to_le_bytes)
        .collect();
    let model = format!(
        r#"{{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], "nodes": [{{"mesh": 0}}],
          "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0}}}}]}}],
          "accessors": [{{"bufferView": 0, "componentType": 5126, "count": 6, "type": "VEC3",
                          "min": [-40.0, -8.0, -120.0], "max": [40.0, 2.0, 80.0]}}],
          "bufferViews": [{{"buffer": 0, "byteLength": {0}}}],
          "buffers": [{{"uri": "beach.bin", "byteLength": {0}}}]}}"#,
        bytes.len()
    );
    disk.write("game/beach.bin", bytes);
    disk.write("game/beach.gltf", model);
    disk.write(
        "game/beach.shore.json",
        r#"{"terrain": "game://models/beach.gltf", "cell_size_m": 0.5, "wave_direction_xz": [0.2, -1.0],
            "lowest_level_m": -1.0, "highest_level_m": 1.0}"#,
    );
    let game = disk.game();
    let cooked = game.join("cooked");
    let options = GltfCookOptions {
        key: Some("game://models/beach.gltf".to_owned()),
        ..GltfCookOptions::default()
    };
    cook_gltf_file(&game.join("beach.gltf"), &cooked, &options).unwrap();
    cook_sea_shore_file(&game.join("beach.shore.json"), &cooked, Some(SHORE), false).unwrap();
}

/// The height of the water below the camera and its brightness, lowest first, over one wave of the beach.
fn look_at_waves(has_beach: bool) -> Option<Vec<(f64, u32)>> {
    const LOOKS_IN_ONE_WAVE: usize = 11;
    let disk = Disk::new();
    disk.write("game/shaders/Height.slang", HEIGHT_SHADER);
    if has_beach {
        cook_beach(&disk);
    }
    let mut play = open_with(disk, PlatformMode::Headless, |config| {
        config.headless_clock = HeadlessClock::FrameSec(4.0 / 60.0);
        config.platform.window.width = 64;
        config.platform.window.height = 36;
    })?;
    let material = Material {
        record: MaterialRecord {
            alpha_mode: AlphaMode::Blend,
            ..MaterialRecord::default()
        },
        custom_shader: Some("game://shaders/Height.slang".to_owned()),
        ..Material::default()
    };
    let _in_use = play.assets().add_made(WATER, material);
    // No color here comes from light, and the light probes of every frame take most of the time on the CPU.
    let exact_colors = json_object! {
        "anti_aliasing": "None",
        "auto_exposure_enabled": false,
        "gi": json_object! { "enabled": false },
    };
    play.patch_tuning("render", &exact_colors).unwrap();

    let eye = WorldPosition::new(40.0, 55.0, -30.0);
    let camera = play.world.query::<(EntityId, &Camera)>().first().unwrap().0;
    let turned = |pitch, yaw| quat_from_pitch_yaw_roll_deg(Vec3::new(pitch, yaw, 0.0));
    let place = |position, rotation| Transform {
        position,
        rotation,
        ..Transform::default()
    };
    play.world.insert(camera, place(eye, turned(-90.0, 0.0)));
    play.world.insert(camera, Exposure { ev100: 14.0 });
    if has_beach {
        let beach = play.world.spawn("Beach");
        let position = WorldPosition::new(eye.x, eye.y - 4.6, eye.z);
        play.world
            .insert(beach, place(position, turned(0.0, -20.0)));
        let shore = SeaShorePath::from_text(SHORE);
        play.world.insert(beach, SeaShore { shore: Some(shore) });
    }
    let sea = play.world.spawn("Sea");
    let position = WorldPosition::new(0.0, 50.0, 0.0);
    play.world.insert(sea, place(position, turned(0.0, 35.0)));
    let waves = Sea {
        wind_speed_mps: 12.0,
        material: Some(MaterialPath::from_text(WATER)),
        ..Sea::default()
    };
    play.world.insert(sea, waves);

    let mut looks = Vec::new();
    for _ in 0..LOOKS_IN_ONE_WAVE {
        play.frames(10);
        let picture = play.draw_picture(true).unwrap();
        let water = Waters::of(&play.world).find(eye).unwrap();
        let middle = (picture.height / 2 * picture.width + picture.width / 2) as usize * 4;
        let color = &picture.rgba8[middle..middle + 3];
        looks.push((water.surface.y, color.iter().map(|&c| u32::from(c)).sum()));
    }
    looks.sort_by(|a, b| a.0.total_cmp(&b.0));
    Some(looks)
}

#[test]
fn the_sea_is_drawn_where_it_carries_things() {
    for has_beach in [false, true] {
        let Some(looks) = look_at_waves(has_beach) else {
            return;
        };
        let (lowest, highest) = (looks[0], looks[looks.len() - 1]);
        assert!(highest.0 > lowest.0 + 0.2, "{looks:?}");
        assert!(highest.1 > lowest.1 + 15, "{looks:?}");
        let grows = looks.windows(2).all(|pair| pair[1].1 + 4 >= pair[0].1);
        assert!(grows, "{looks:?}");
    }
}
