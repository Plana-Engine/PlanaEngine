use plana_asset::format::{MANIFEST_SCHEMA_VERSION, StaticVertex};
use plana_asset::lease::{Lease, LoadState};
use plana_asset::mesh::Mesh;
use plana_core::json_object;

use crate::{Cooked, TestMesh};

const ONE: &str = "cooked/one.passet";
const TWO: &str = "cooked/two.passet";
const OTHER: &str = "cooked/other.passet";

fn cooked_meshes() -> Cooked {
    let cooked = Cooked::new();
    cooked.files.set(ONE, TestMesh::new(1).cook());
    cooked.files.set(TWO, TestMesh::new(2).cook());
    cooked.files.set(OTHER, TestMesh::new(5).cook());
    cooked
}

impl Cooked {
    fn mesh(&self, key: &str) -> Lease<Mesh> {
        self.assets.load_now(key)
    }

    /// Of what is loaded now, without waiting.
    fn count_corners(&self, key: &str) -> usize {
        let lease: Lease<Mesh> = self.assets.load(key);
        lease.get().map_or(0, |mesh| mesh.vertices.len())
    }

    fn count_loads(&self) -> Option<u64> {
        self.assets.inspect().get("CompletedAsyncLoads").as_u64()
    }
}

#[test]
fn a_manifest_swaps_the_assets_in_use_whose_cooked_file_changed() {
    let cooked = cooked_meshes();
    cooked.load_routes(&[
        ("engine://rock", ONE),
        ("engine://rock/mesh_0", ONE),
        ("engine://rock_copy", ONE),
        ("engine://tree", OTHER),
    ]);
    let rock = cooked.mesh("engine://rock");
    let part = cooked.mesh("engine://rock/mesh_0");
    let _copy = cooked.mesh("engine://rock_copy");
    let tree = cooked.mesh("engine://tree");
    let old = rock.get().unwrap().clone();
    let revision = cooked.assets.manifest_revision();

    cooked.load_routes(&[
        ("engine://rock", TWO),
        ("engine://rock/mesh_0", TWO),
        ("engine://rock_copy", ONE),
        ("engine://tree", OTHER),
    ]);

    assert!(cooked.assets.manifest_revision() > revision);
    assert_eq!(rock.state(), LoadState::Unloaded);
    assert_eq!(part.state(), LoadState::Unloaded);
    assert_eq!(old.vertices.len(), 3);
    assert_eq!(cooked.count_corners("engine://rock"), 6);
    assert_eq!(cooked.count_corners("engine://rock/mesh_0"), 6);
    let copy = cooked.mesh("engine://rock_copy");
    assert_eq!(copy.get().unwrap().vertices.len(), 3);
    assert_eq!(tree.state(), LoadState::Ready);
}

#[test]
fn a_manifest_leaves_unused_unchanged_and_made_assets_alone() {
    let cooked = cooked_meshes();
    cooked.load_routes(&[("engine://rock", ONE), ("engine://made", ONE)]);
    drop(cooked.mesh("engine://rock"));
    let mut mesh = Mesh::default();
    mesh.vertices.resize(9, StaticVertex::default());
    let made = cooked.assets.add_made("engine://made", mesh);

    let loads_before = cooked.count_loads();
    cooked.load_routes(&[("engine://rock", ONE), ("engine://made", TWO)]);
    assert_eq!(cooked.count_corners("engine://rock"), 3);
    assert_eq!(cooked.count_loads(), loads_before);
    assert_eq!(made.state(), LoadState::Ready);
    assert_eq!(cooked.count_corners("engine://made"), 9);

    cooked.load_routes(&[("engine://rock", TWO), ("engine://made", TWO)]);
    assert_eq!(cooked.count_loads(), loads_before);
    assert_eq!(cooked.assets.inspect().get("AliveMeshes").as_u64(), Some(1));
}

#[test]
fn a_manifest_drops_the_assets_that_it_no_longer_names() {
    let cooked = cooked_meshes();
    cooked.load_routes(&[("engine://rock/anim_old", ONE), ("engine://tree", TWO)]);
    let old = cooked.mesh("engine://rock/anim_old");
    let tree = cooked.mesh("engine://tree");
    assert_eq!(old.state(), LoadState::Ready);

    // The old cooked file is still there.
    cooked.load_routes(&[("engine://rock/anim_new", ONE), ("engine://tree", TWO)]);

    assert_eq!(old.state(), LoadState::Unloaded);
    assert_eq!(cooked.count_corners("engine://rock/anim_old"), 0);
    assert_eq!(
        cooked.mesh("engine://rock/anim_new").state(),
        LoadState::Ready
    );
    assert_eq!(tree.state(), LoadState::Ready);
}

#[test]
fn a_manifest_keeps_what_another_manifest_names() {
    let cooked = cooked_meshes();
    cooked.load_routes(&[("engine://rock", ONE)]);
    let other = json_object! {
        "SchemaVersion": MANIFEST_SCHEMA_VERSION,
        "Assets": json_object! {"engine://tree": ONE},
    };
    cooked
        .files
        .set("cooked/other.json", other.to_compact_text());
    cooked.assets.load_manifest("cooked/other.json").unwrap();
    assert_eq!(cooked.mesh("engine://rock").state(), LoadState::Ready);
    assert_eq!(cooked.mesh("engine://tree").state(), LoadState::Ready);
}
