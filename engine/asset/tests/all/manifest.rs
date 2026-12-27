use std::sync::Arc;

use plana_asset::format::AssetKind;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Mat4;

use crate::{Cooked, MANIFEST, assert_fails};

#[test]
fn a_manifest_that_does_not_load_says_why() {
    let cooked = Cooked::new();
    let load = |name: &str, text: &str| {
        cooked.files.set(name, text);
        cooked.assets.load_manifest(name)
    };
    assert_fails(
        cooked.assets.load_manifest("cooked/missing.json"),
        "asset manifest: ",
    );
    assert_fails(
        load(
            "cooked/old.json",
            r#"{"SchemaVersion": 1, "Assets": {}, "Models": {}}"#,
        ),
        "asset manifest 'cooked/old.json' is SchemaVersion 1 (expected ",
    );
    assert_fails(
        load(
            "cooked/broken.json",
            r#"{"SchemaVersion": 3, "Assets": 3, "Models": {}}"#,
        ),
        "malformed asset manifest 'cooked/broken.json': ",
    );
}

const KIT: &str = "engine://models/kit";

fn kit_manifest() -> Json {
    let text = br#"{
        "SchemaVersion": 3,
        "Assets": {
            "engine://models/kit/mesh0": {"CookedPath": "cooked/mesh0.passet", "ContentHash": "h", "Kind": "Mesh"},
            "engine://models/kit/avatar": "cooked/kit.avatar.json"
        },
        "Models": {
            "engine://models/kit": {
                "Skeleton": "engine://models/kit/skeleton",
                "Animations": ["engine://models/kit/anim_Idle"],
                "Nodes": [
                    {"Name": "Body", "Mesh": "engine://models/kit/mesh0",
                     "Matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 2,3,4,1], "Materials": ["engine://models/kit/mat0"]},
                    {"Name": "Hat", "Mesh": "engine://models/kit/mesh1", "Skeleton": "engine://models/kit/skeleton_b"}
                ]
            }
        }
    }"#;
    Json::parse(text).unwrap()
}

fn kit_of(manifest: &mut Json) -> &mut Json {
    manifest.entry("Models").entry(KIT)
}
fn body_of(manifest: &mut Json) -> &mut Json {
    kit_of(manifest).entry("Nodes").at_mut(0)
}

#[test]
fn a_manifest_lists_assets_and_models_and_a_malformed_one_changes_nothing() {
    let cooked = Cooked::new();
    let assets = &cooked.assets;
    cooked.files.set(MANIFEST, kit_manifest().to_compact_text());
    assets.load_manifest(MANIFEST).unwrap();
    let cooked_path = |key: &str| assets.cooked_path(key);
    assert_eq!(
        cooked_path("engine://models/kit/mesh0").unwrap(),
        "cooked/mesh0.passet"
    );
    assert_eq!(
        cooked_path("engine://models/kit/avatar").unwrap(),
        "cooked/kit.avatar.json"
    );
    assert_eq!(
        assets.cooked_kind("engine://models/kit/mesh0"),
        Some(AssetKind::Mesh)
    );
    let kit = assets.cooked_model(KIT).unwrap();
    assert_eq!(kit.animation_paths, ["engine://models/kit/anim_Idle"]);
    let [body, hat] = &kit.nodes[..] else {
        panic!("{} nodes", kit.nodes.len());
    };
    assert_eq!(body.local_to_model.w_axis.to_array(), [2.0, 3.0, 4.0, 1.0]);
    assert_eq!(body.local_to_model.x_axis.w, 0.0);
    assert_eq!(body.material_paths, ["engine://models/kit/mat0"]);
    assert_eq!(
        body.skeleton_path.as_deref(),
        Some("engine://models/kit/skeleton")
    );
    assert_eq!(
        hat.skeleton_path.as_deref(),
        Some("engine://models/kit/skeleton_b")
    );
    assert_eq!(hat.local_to_model, Mat4::IDENTITY);

    let changes: [(&str, fn(&mut Json)); 10] = [
        ("SchemaVersion", |all| all.set("SchemaVersion", 1)),
        ("SchemaVersion", |all| all.set("SchemaVersion", "2")),
        ("Matrix", |all| body_of(all).set("Matrix", vec![1, 0, 0])),
        ("Colour", |all| body_of(all).set("Colour", "red")),
        ("Mesh", |all| body_of(all).set("Mesh", "models/kit/mesh0")),
        ("Nodes", |all| kit_of(all).set("Nodes", 3)),
        ("Nodes", |all| kit_of(all).remove("Nodes")),
        ("CookedPath", |all| {
            let mesh = all.entry("Assets").entry("engine://models/kit/mesh0");
            mesh.set("CookedPath", 7);
        }),
        ("CookedPath", |all| {
            let kind_only = json_object! {"Kind": "Mesh"};
            all.entry("Assets")
                .set("engine://models/kit/mesh2", kind_only);
        }),
        ("models/kit", |all| {
            all.entry("Assets").set("models/kit", "cooked/kit.passet");
        }),
    ];
    for (named, change) in changes {
        let mut broken = kit_manifest();
        change(&mut broken);
        cooked.files.set(MANIFEST, broken.to_compact_text());
        assert_fails(assets.load_manifest(MANIFEST), named);
    }
    assert_eq!(
        cooked_path("engine://models/kit/mesh0").unwrap(),
        "cooked/mesh0.passet"
    );
    assert!(Arc::ptr_eq(&assets.cooked_model(KIT).unwrap(), &kit));

    let mut recooked = kit_manifest();
    kit_of(&mut recooked).set("Skeleton", "engine://models/kit/skeleton_v2");
    cooked.files.set(MANIFEST, recooked.to_compact_text());
    assets.load_manifest(MANIFEST).unwrap();
    let new = assets.cooked_model(KIT).unwrap();
    assert_eq!(
        new.skeleton_path.as_deref(),
        Some("engine://models/kit/skeleton_v2")
    );
    assert_eq!(
        kit.skeleton_path.as_deref(),
        Some("engine://models/kit/skeleton")
    );
}

#[test]
fn cooked_paths_stand_in_the_content_root_of_their_manifest() {
    let cooked = Cooked::new();
    let manifest = json_object! {
        "SchemaVersion": 3,
        "Assets": json_object! {"game://rock": "cooked/rock.passet"},
    };
    let path = "game://cooked/asset_manifest.json";
    cooked.files.set(path, manifest.to_compact_text());
    cooked.assets.load_manifest(path).unwrap();
    let rock = cooked.assets.cooked_path("game://rock");
    assert_eq!(rock.unwrap(), "game://cooked/rock.passet");
}
