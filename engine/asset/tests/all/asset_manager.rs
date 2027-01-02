use std::sync::atomic::Ordering;
use std::sync::{Arc, Barrier, Mutex, mpsc};

use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::humanoid::Avatar;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::mesh_geometry::MeshGeometry;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::texture::Texture;
use plana_core::error::{ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging;

use crate::{Cooked, MANIFEST, SharedMemory, TEXTURE_HEADER, TestMesh};

fn check_cache_of<T: LoadedAsset>(make: impl Fn() -> T) {
    let Cooked { assets, .. } = Cooked::new();
    let key = "engine://memory/asset";
    let first = assets.add_made(key, make());
    assert_eq!(first.state(), LoadState::Ready);
    assert_eq!(first.user_count(), 1);
    {
        let again: Lease<T> = assets.load(key);
        assert_eq!(again, first);
        #[expect(clippy::redundant_clone, reason = "the copy counts as a user")]
        let copy = first.clone();
        assert_eq!(copy.user_count(), 3);
    }
    assert_eq!(first.user_count(), 1);

    let second = assets.add_made(key, make());
    assert_ne!(second, first);
    assert_eq!(first.state(), LoadState::Unloaded);
    assert!(first.get().is_none());
    assert_eq!(second.user_count(), 1);
    assert_eq!(assets.unload_unused(), 0);
    drop(second);
    assert_eq!(assets.unload_unused(), 1);

    let missing: Lease<T> = assets.load("engine://missing/asset");
    missing.wait();
    assert_eq!(missing.state(), LoadState::Failed);
    let again: Lease<T> = assets.load_now("engine://missing/asset");
    assert_eq!(again, missing);
    assert_eq!(missing.user_count(), 2);
    assert_eq!(assets.unload_unused(), 0);
    drop((missing, again));
    assert_eq!(assets.unload_unused(), 1);
}

#[test]
fn every_kind_of_asset_is_shared_and_unloaded_the_same_way() {
    check_cache_of(Mesh::default);
    check_cache_of(|| Texture {
        logical_path: String::new(),
        content_hash: None,
        header: TEXTURE_HEADER,
        mips: Vec::new(),
    });
    check_cache_of(Material::default);
    check_cache_of(Skeleton::default);
    check_cache_of(AnimationClip::default);
}

#[test]
fn a_file_that_does_not_load_is_logged_with_its_key_and_the_reason() {
    let cooked = Cooked::new();
    cooked.files.set("cooked/short.passet", vec![0; 30]);
    cooked.load_routes(&[
        ("engine://test/unlogged_name", "cooked/missing.passet"),
        ("engine://test/short", "cooked/short.passet"),
    ]);
    let lines = Arc::new(Mutex::new(Vec::new()));
    let kept = lines.clone();
    logging::start();
    let _listening = logging::listen(move |message| {
        kept.lock().unwrap().push(message.text.to_owned());
    });
    let missing: Lease<Mesh> = cooked.assets.load_now("engine://test/unlogged_name");
    assert_eq!(missing.error().unwrap().code, ErrorCode::NotFound);
    let short: Lease<Mesh> = cooked.assets.load_now("engine://test/short");
    assert_eq!(short.state(), LoadState::Failed);
    let lines = lines.lock().unwrap();
    let logged = |key: &str, reason: &str| {
        lines
            .iter()
            .any(|line| line.contains(key) && line.contains(reason))
    };
    assert!(logged(
        "'engine://test/unlogged_name'",
        "no such cooked file"
    ));
    assert!(logged(
        "'engine://test/short'",
        "shorter than a container header"
    ));
}

#[test]
fn keys_with_one_cooked_file_share_the_asset() {
    let cooked = Cooked::new();
    cooked
        .files
        .set("cooked/one.passet", TestMesh::new(1).cook());
    cooked.load_routes(&[
        ("engine://rock", "cooked/one.passet"),
        ("engine://rock_alias", "cooked/one.passet"),
    ]);
    let rock: Lease<Mesh> = cooked.assets.load("engine://rock");
    let alias: Lease<Mesh> = cooked.assets.load_now("engine://rock_alias");
    assert_eq!(rock, alias);
    assert_eq!(rock.get().unwrap().vertices.len(), 3);
    assert!(
        cooked
            .assets
            .is_same_asset("engine://rock", "engine://rock_alias")
    );
    drop((rock, alias));
    assert_eq!(cooked.assets.unload_unused(), 1);
}

#[test]
fn the_sources_of_assets_are_listed_without_the_parts_of_models() {
    let cooked = Cooked::new();
    let manifest = json_object! {
        "schema_version": plana_asset::format::MANIFEST_SCHEMA_VERSION,
        "assets": json_object! {
            "engine://kit.glb/mesh_a/b": "cooked/one.passet",
            "engine://sky.png": "cooked/two.passet",
        },
        "models": json_object! {"engine://kit.glb": json_object! {"nodes": Vec::<Json>::new()}},
    };
    cooked.files.set(MANIFEST, manifest.to_compact_text());
    cooked.assets.load_manifest(MANIFEST).unwrap();
    let sources = Vec::from_iter(cooked.assets.list_sources());
    assert_eq!(sources, ["engine://kit.glb", "engine://sky.png"]);
}

#[test]
fn a_key_must_name_its_content_root() {
    let Cooked { assets, .. } = Cooked::new();
    for key in [
        "",
        "textures/odd",
        "engine://",
        "engine://textures\\odd",
        "0123456789abcdef",
    ] {
        let lease: Lease<Texture> = assets.load(key);
        assert_eq!(lease.state(), LoadState::Failed, "{key}");
        assert!(assets.cooked_path(key).is_none());
    }
    assert_eq!(assets.inspect()["alive_textures"].as_u64(), Some(0));
}

#[test]
fn waiting_for_one_asset_does_not_wait_for_other_work_and_reads_it_once() {
    let cooked = Cooked::new();
    cooked
        .files
        .set("cooked/one.passet", TestMesh::new(1).cook());
    cooked.load_routes(&[("engine://rock", "cooked/one.passet")]);
    let reads_before = cooked.files.read_count.load(Ordering::Relaxed);

    let pool = rayon::ThreadPoolBuilder::new()
        .num_threads(1)
        .build()
        .unwrap();
    let (release, released) = mpsc::channel::<()>();
    pool.spawn(move || released.recv().unwrap());
    let rock: Lease<Mesh> = pool.in_place_scope(|_| cooked.assets.load("engine://rock"));
    rock.wait();
    assert_eq!(rock.state(), LoadState::Ready);
    release.send(()).unwrap();

    cooked.assets.load_now::<Mesh>("engine://rock");
    let reads = cooked.files.read_count.load(Ordering::Relaxed);
    assert_eq!(reads, reads_before + 1);
}

fn humanoid_skeleton() -> Skeleton {
    let joint = |name: &str| Joint {
        name: name.to_owned(),
        ..Joint::default()
    };
    Skeleton {
        joints: vec![joint("Bip001 Pelvis"), joint("Bip001 Head")],
        ..Skeleton::default()
    }
}

#[test]
fn an_avatar_comes_from_its_file_or_from_the_names_of_the_joints() {
    let cooked = Cooked::new();
    let model = json_object! {
        "skeleton": "engine://hero/skeleton",
        "avatar": "engine://hero/avatar",
        "nodes": Vec::<plana_core::json::Json>::new(),
    };
    let manifest = json_object! {
        "schema_version": plana_asset::format::MANIFEST_SCHEMA_VERSION,
        "assets": json_object! {"engine://hero/avatar": "cooked/hero.avatar.json"},
        "models": json_object! {"engine://hero": model},
    };
    cooked.files.set(MANIFEST, manifest.to_compact_text());
    let mut named = Avatar::from_joint_names(&humanoid_skeleton());
    for bone in &mut named.bones {
        bone.joint_index = None;
    }
    let text = named.to_json_text();
    cooked.files.set("cooked/hero.avatar.json", text);
    cooked.assets.load_manifest(MANIFEST).unwrap();

    let hips = plana_asset::humanoid::BoneId::Hips;
    let early = cooked
        .assets
        .find_or_load_avatar("engine://hero/mesh_0")
        .unwrap();
    assert_eq!(early.joint_index(hips), None);
    let _skeleton = cooked
        .assets
        .add_made("engine://hero/skeleton", humanoid_skeleton());
    let avatar = cooked
        .assets
        .find_or_load_avatar("engine://hero/mesh_0")
        .unwrap();
    assert_eq!(avatar.joint_index(hips), Some(0));
    let again = cooked
        .assets
        .find_or_load_avatar("engine://hero/mesh_0")
        .unwrap();
    assert!(Arc::ptr_eq(&avatar, &again));

    assert!(
        cooked
            .assets
            .find_or_load_avatar("engine://other/skeleton")
            .is_none()
    );
    let _other = cooked
        .assets
        .add_made("engine://other/skeleton", humanoid_skeleton());
    let by_name = cooked
        .assets
        .find_or_load_avatar("engine://other/skeleton")
        .unwrap();
    assert_eq!(by_name.joint_index(hips), Some(0));

    cooked
        .assets
        .add_made_avatar("engine://hero/mesh_0", Avatar::default());
    cooked.assets.load_manifest(MANIFEST).unwrap();
    let made = cooked
        .assets
        .find_or_load_avatar("engine://hero/mesh_0")
        .unwrap();
    assert_eq!(made.mapped_bone_count(), 0);
}

/// Files that two threads read at the same moment.
struct ReadAtOnce {
    files: SharedMemory,
    readers: Barrier,
}

impl Files for ReadAtOnce {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        self.readers.wait();
        self.files.read(path)
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.files.write(path, text)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        self.files.list(folder, suffix)
    }
}

#[test]
fn threads_that_read_an_avatar_at_once_share_it() {
    const KEY: &str = "engine://hero/avatar.json";
    let files = SharedMemory::default();
    let avatar = Avatar::from_joint_names(&humanoid_skeleton());
    files.set(KEY, avatar.to_json_text());
    let assets = AssetManager::new(Arc::new(ReadAtOnce {
        files,
        readers: Barrier::new(2),
    }));
    let load = || assets.find_or_load_avatar(KEY).unwrap();
    let (first, second) = std::thread::scope(|scope| {
        let first = scope.spawn(load);
        (load(), first.join().unwrap())
    });
    assert!(Arc::ptr_eq(&first, &second));
    assert!(Arc::ptr_eq(&first, &load()));
}

#[test]
fn the_geometry_of_a_model_is_all_its_meshes_in_place() {
    let cooked = Cooked::new();
    cooked
        .files
        .set("cooked/one.passet", TestMesh::new(1).cook());
    let node = |x: f64| {
        let mut matrix: Vec<f64> = vec![0.0; 16];
        for (index, value) in [(0, 1.0), (5, 1.0), (10, 1.0), (15, 1.0), (12, x)] {
            matrix[index] = value;
        }
        json_object! {"name": "Part", "mesh": "engine://kit/mesh_0", "matrix": matrix}
    };
    let manifest = json_object! {
        "schema_version": plana_asset::format::MANIFEST_SCHEMA_VERSION,
        "assets": json_object! {"engine://kit/mesh_0": "cooked/one.passet"},
        "models": json_object! {"engine://kit": json_object! {"nodes": vec![node(2.0), node(5.0)]}},
    };
    cooked.files.set(MANIFEST, manifest.to_compact_text());
    cooked.assets.load_manifest(MANIFEST).unwrap();

    let geometry = MeshGeometry::load(Some(&cooked.assets), "engine://kit");
    assert_eq!(geometry.leases.len(), 2);
    assert_eq!(geometry.indices, [0, 1, 2, 3, 4, 5]);
    assert_eq!(geometry.positions[0].x, 2.0);
    assert_eq!(geometry.positions[3].x, 5.0);

    let builtin = MeshGeometry::load(None, "engine://primitives/box");
    assert!(!builtin.positions.is_empty() && builtin.leases.is_empty());
    let without_assets = MeshGeometry::load(None, "engine://kit");
    assert_eq!(without_assets.positions, []);
}
