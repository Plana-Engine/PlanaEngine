use std::path::Path;

use plana_asset::format::{MAX_MESH_LODS, MaterialRecord};
use plana_asset::terrain::Terrain;
use plana_cooker::terrain::cook_terrain_file;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_pictures::file::{save_gray16_png, save_png};
use plana_render::Picture;
use plana_render::scene::{ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::ToneMapOperator;

use crate::pictures::{
    add_material, assert_no_complaints, engine_and_game_assets, open_renderer, pixel,
};

const RED: &str = "engine://test/red_ground";
const BLUE: &str = "engine://test/blue_ground";
const GROUND: &str = "game://hills.terrain.json";

/// 64 m by 64 m of hills whose first ground material changes to the second from west to east.
fn cook_hills(game: &Path) {
    const CORNERS: u32 = 65;
    let layers = [RED, BLUE].map(|path| format!(r#"{{"material_asset_path": "{path}"}}"#));
    let description = format!(
        r#"{{"cell_size_m": 1.0, "lowest_m": -2.0, "highest_m": 12.0, "layers": [{}]}}"#,
        layers.join(",")
    );
    let file = game.join("hills.terrain.json");
    std::fs::write(&file, description).unwrap();
    let corners = (0..CORNERS).flat_map(|z| (0..CORNERS).map(move |x| [x, z]));
    let height = |[x, z]: [u32; 2]| {
        let share = 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
        (share * 65535.0).round() as u16
    };
    let heights: Vec<u16> = corners.clone().map(height).collect();
    save_gray16_png(&game.join("hills.terrain.heights.png"), CORNERS, &heights).unwrap();
    let shares = corners.flat_map(|[x, _]| {
        let second = (x * 255 / (CORNERS - 1)) as u8;
        [255 - second, second, 0, 0]
    });
    let shares = Picture {
        width: CORNERS,
        height: CORNERS,
        rgba8: shares.collect(),
    };
    save_png(&game.join("hills.terrain.layers.png"), &shares, None).unwrap();
    cook_terrain_file(&file, &game.join("cooked"), Some(GROUND), false).unwrap();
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
    const SIZE: u32 = 256;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let game = tempfile::tempdir().unwrap();
    cook_hills(game.path());
    let assets = engine_and_game_assets(game.path());
    assets
        .load_manifest("game://cooked/asset_manifest.json")
        .unwrap();
    let of_color = |red, blue| MaterialRecord {
        base_color: [red, 0.05, blue, 1.0],
        ..MaterialRecord::default()
    };
    let _materials = [
        add_material(&assets, RED, of_color(0.8, 0.05)),
        add_material(&assets, BLUE, of_color(0.05, 0.8)),
    ];
    let terrain = Terrain::load(&assets, GROUND).unwrap();
    terrain.wait();
    let tiles: Vec<_> = terrain.loaded().collect();
    assert!(!tiles.is_empty());

    for lod in 0..MAX_MESH_LODS as u32 {
        let mut scene = RenderScene::default();
        // Straight down at the whole ground.
        scene.camera.world_origin = WorldPosition::new(0.0, 60.0, 0.0);
        scene.camera.forward = Vec3::NEG_Y;
        scene.camera.up = Vec3::NEG_Z;
        scene.direction_to_sun = Vec3::Y;
        scene.post_process.auto_exposure_enabled = false;
        scene.post_process.tone_mapper = ToneMapOperator::Neutral;
        let tiles = (1..).zip(&tiles).map(|(id, tile)| {
            let shape = ObjectShape::Cooked(StringId::new(&tile.logical_path));
            SceneObject {
                forced_lod: Some(lod),
                ..SceneObject::new(id, shape, Placement::default())
            }
        });
        scene.objects = tiles.collect();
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
