use plana_asset::format::{MAX_MESH_LODS, MaterialRecord, TerrainHeader};
use plana_asset::terrain::Terrain;
use plana_core::asset_path::MaterialPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_physics::landscape::TerrainLayer;
use plana_render::Picture;
use plana_render::scene::{ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::ToneMapOperator;
use plana_render_extract::{make_terrain_material, make_terrain_tile, make_weights_texture};

use crate::pictures::{add_material, assert_no_complaints, engine_assets, open_renderer, pixel};

/// 64 m by 64 m of hills whose first ground material changes to the second from west to east.
fn hills() -> Terrain {
    const SAMPLES: u32 = 65;
    let corners = (0..SAMPLES).flat_map(|z| (0..SAMPLES).map(move |x| [x, z]));
    let height = |[x, z]: [u32; 2]| {
        let share = 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
        (share * 65535.0).round() as u16
    };
    let weights = |[x, _]: [u32; 2]| {
        let second = x * 255 / (SAMPLES - 1);
        (255 - second) | (second << 8)
    };
    Terrain {
        header: TerrainHeader {
            sample_count_x: SAMPLES,
            sample_count_z: SAMPLES,
            cell_size_m: 1.0,
            lowest_m: -2.0,
            highest_m: 12.0,
        },
        heights: corners.clone().map(height).collect(),
        layer_weights_rgba8: corners.map(weights).collect(),
        ..Terrain::default()
    }
}

/// How much red and blue there is between these columns.
fn red_and_blue(picture: &Picture, columns: std::ops::Range<u32>) -> [u64; 2] {
    let pixels = columns.flat_map(|x| (0..picture.height).map(move |y| pixel(picture, x, y)));
    pixels.fold([0, 0], |[red, blue], [r, _, b, _]| {
        [red + u64::from(r), blue + u64::from(b)]
    })
}

#[test]
fn a_terrain_shows_each_ground_material_where_its_weight_is_on_every_level() {
    const RED: &str = "engine://test/red_ground";
    const BLUE: &str = "engine://test/blue_ground";
    const GROUND: &str = "engine://test/ground";
    const WEIGHTS: &str = "engine://test/ground_weights";
    const TILE: &str = "engine://test/ground_tile";
    const SIZE: u32 = 256;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let of_color = |red, blue| MaterialRecord {
        base_color: [red, 0.05, blue, 1.0],
        ..MaterialRecord::default()
    };
    let layers = [RED, BLUE].map(|path| TerrainLayer {
        material_asset_path: MaterialPath::new(path),
        ..TerrainLayer::default()
    });
    let terrain = hills();
    let _materials = [
        add_material(&assets, RED, of_color(0.8, 0.05)),
        add_material(&assets, BLUE, of_color(0.05, 0.8)),
        assets.add_made(GROUND, make_terrain_material(&layers, WEIGHTS.to_owned())),
    ];
    let _weights = assets.add_made(WEIGHTS, make_weights_texture(&terrain));
    let tile = make_terrain_tile(&terrain, [0, 0], GROUND.to_owned());
    let _tile = assets.add_made(TILE, tile);

    for lod in 0..MAX_MESH_LODS as u32 {
        let mut scene = RenderScene::default();
        // Straight down at the whole tile.
        scene.camera.world_origin = WorldPosition::new(0.0, 60.0, 0.0);
        scene.camera.forward = -Vec3::UP;
        scene.camera.up = Vec3::FORWARD;
        scene.direction_to_sun = Vec3::UP;
        scene.post_process.auto_exposure_enabled = false;
        scene.post_process.tone_mapper = ToneMapOperator::Neutral;
        let shape = ObjectShape::Cooked(StringId::new(TILE));
        scene.objects = vec![SceneObject {
            wait_for_assets: true,
            forced_lod: Some(lod),
            ..SceneObject::new(1, shape, Placement::default())
        }];
        for _ in 0..3 {
            renderer.draw(&scene, &assets, (SIZE, SIZE)).unwrap();
        }
        assert_no_complaints();
        let picture = renderer.read_picture().unwrap();
        let [red, blue] = red_and_blue(&picture, 0..SIZE / 2);
        assert!(2 * red > 3 * blue, "level {lod}: west {red} {blue}");
        let [red, blue] = red_and_blue(&picture, SIZE / 2..SIZE);
        assert!(2 * blue > 3 * red, "level {lod}: east {red} {blue}");
    }
}
