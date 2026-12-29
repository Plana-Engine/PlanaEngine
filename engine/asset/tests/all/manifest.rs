use std::sync::Arc;

use plana_asset::format::{AssetKind, MANIFEST_SCHEMA_VERSION};
use plana_asset::mesh_geometry::MeshGeometry;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec3};

use crate::{Cooked, MANIFEST, TestMesh, assert_fails};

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
            r#"{"schema_version": 1, "assets": {}, "models": {}}"#,
        ),
        "asset manifest 'cooked/old.json' is schema_version 1 (expected ",
    );
    assert_fails(
        load(
            "cooked/broken.json",
            r#"{"schema_version": 3, "assets": 3, "models": {}}"#,
        ),
        "malformed asset manifest 'cooked/broken.json': ",
    );
}

const KIT: &str = "engine://models/kit";

fn kit_manifest() -> Json {
    let text = br#"{
        "schema_version": 3,
        "assets": {
            "engine://models/kit/mesh0": {"cooked_path": "cooked/mesh0.passet", "content_hash": "h", "kind": "Mesh"},
            "engine://models/kit/avatar": "cooked/kit.avatar.json"
        },
        "models": {
            "engine://models/kit": {
                "skeleton": "engine://models/kit/skeleton",
                "animations": ["engine://models/kit/anim_Idle"],
                "nodes": [
                    {"name": "Body", "mesh": "engine://models/kit/mesh0",
                     "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 2,3,4,1], "materials": ["engine://models/kit/mat0"]},
                    {"name": "Hat", "mesh": "engine://models/kit/mesh1", "skeleton": "engine://models/kit/skeleton_b"}
                ]
            }
        }
    }"#;
    Json::parse(text).unwrap()
}

fn kit_of(manifest: &mut Json) -> &mut Json {
    &mut manifest["models"][KIT]
}
fn body_of(manifest: &mut Json) -> &mut Json {
    &mut kit_of(manifest)["nodes"][0]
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
        ("schema_version", |all| all.set("schema_version", 1)),
        ("schema_version", |all| all.set("schema_version", "2")),
        ("matrix", |all| body_of(all).set("matrix", vec![1, 0, 0])),
        ("colour", |all| body_of(all).set("colour", "red")),
        ("mesh", |all| body_of(all).set("mesh", "models/kit/mesh0")),
        ("nodes", |all| kit_of(all).set("nodes", 3)),
        ("nodes", |all| kit_of(all).remove("nodes")),
        ("cooked_path", |all| {
            let mesh = &mut all["assets"]["engine://models/kit/mesh0"];
            mesh.set("cooked_path", 7);
        }),
        ("cooked_path", |all| {
            let kind_only = json_object! {"kind": "Mesh"};
            all["assets"].set("engine://models/kit/mesh2", kind_only);
        }),
        ("models/kit", |all| {
            all["assets"].set("models/kit", "cooked/kit.passet");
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
    kit_of(&mut recooked).set("skeleton", "engine://models/kit/skeleton_v2");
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
        "schema_version": 3,
        "assets": json_object! {"game://rock": "cooked/rock.passet"},
    };
    let path = "game://cooked/asset_manifest.json";
    cooked.files.set(path, manifest.to_compact_text());
    cooked.assets.load_manifest(path).unwrap();
    let rock = cooked.assets.cooked_path("game://rock");
    assert_eq!(rock.unwrap(), "game://cooked/rock.passet");
}

/// A floor whose front is up still has its front up when its node is mirrored along X.
#[test]
fn a_mirrored_part_keeps_its_front() {
    let cooked = Cooked::new();
    let mut floor = TestMesh::new(1);
    floor.vertices[0].position = [0.0, 0.0, 0.0];
    floor.vertices[1].position = [0.0, 0.0, 1.0];
    floor.vertices[2].position = [1.0, 0.0, 0.0];
    cooked.files.set("cooked/one.passet", floor.cook());
    let node = |scale_x: f64| {
        let mut matrix: Vec<f64> = vec![0.0; 16];
        for (index, value) in [(0, scale_x), (5, 1.0), (10, 1.0), (15, 1.0)] {
            matrix[index] = value;
        }
        json_object! {"name": "Floor", "mesh": "engine://kit/mesh_0", "matrix": matrix}
    };
    let manifest = json_object! {
        "schema_version": MANIFEST_SCHEMA_VERSION,
        "assets": json_object! {"engine://kit/mesh_0": "cooked/one.passet"},
        "models": json_object! {"engine://kit": json_object! {"nodes": vec![node(1.0), node(-1.0)]}},
    };
    cooked.files.set(MANIFEST, manifest.to_compact_text());
    cooked.assets.load_manifest(MANIFEST).unwrap();

    let geometry = MeshGeometry::load(Some(&cooked.assets), "engine://kit");
    assert_eq!(geometry.indices.len(), 6);
    let front = |triangle: usize| -> Vec3 {
        let corner = |at: usize| geometry.positions[geometry.indices[triangle * 3 + at] as usize];
        (corner(1) - corner(0)).cross(corner(2) - corner(0))
    };
    assert!(front(0).y > 0.0, "the floor as it was made");
    assert!(front(1).y > 0.0, "the mirrored floor");
}
