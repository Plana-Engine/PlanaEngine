use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_physics::terrain::{Terrain, TerrainLayer};

fn read<T: FieldValue>(text: &str) -> plana_core::error::Result<T> {
    T::from_json(&Json::parse(text.as_bytes())?, FieldFilter::InFile)
}

#[test]
fn terrain_layers_keep_their_order_and_need_a_material() {
    let terrain: Terrain = read(
        r#"{"layers": [{"material_asset_path": "game://materials/grass", "tile_size_m": 3.0},
            {"material_asset_path": "game://materials/rock"}]}"#,
    )
    .unwrap();
    let layers = terrain.layers.iter();
    let layers: Vec<_> = layers
        .map(|layer| (layer.material_asset_path.as_str(), layer.tile_size_m))
        .collect();
    assert_eq!(
        layers,
        [
            ("game://materials/grass", 3.0),
            ("game://materials/rock", 2.0)
        ]
    );
    assert!(read::<TerrainLayer>(r#"{"tile_size_m": 2.0}"#).is_err());
    let flat = r#"{"material_asset_path": "game://materials/grass", "tile_size_m": 0.0}"#;
    assert!(read::<TerrainLayer>(flat).is_err());
}
