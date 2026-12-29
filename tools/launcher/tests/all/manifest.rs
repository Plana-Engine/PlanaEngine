use plana_core::error::{ErrorCode, Result};
use plana_launcher::manifest::{ReleaseAsset, ReleaseFile, ReleaseManifest, ReleasePack, Version};

use crate::{release, some_hash};

fn write_and_read(manifest: &ReleaseManifest) -> Result<ReleaseManifest> {
    ReleaseManifest::parse(manifest.to_text().as_bytes())
}

fn pack_with(path: &str) -> ReleasePack {
    ReleasePack {
        name: "program".to_owned(),
        archive: ReleaseAsset {
            release_tag: "v2".to_owned(),
            file_name: "program.tar.gz".to_owned(),
            size: 5_000_000_000,
            sha256: some_hash(),
        },
        earlier_archives: Vec::new(),
        files: vec![ReleaseFile {
            path: path.to_owned(),
            size: 3,
            sha256: some_hash(),
            earlier_archive: None,
        }],
    }
}

#[test]
fn a_release_manifest_survives_writing_and_reading() {
    let mut manifest = release("3");
    manifest.notes = vec!["first".to_owned(), "second".to_owned()];
    manifest.products[0].packs = vec!["program".to_owned()];
    manifest.packs = vec![pack_with("a/b.txt")];
    assert_eq!(write_and_read(&manifest).unwrap(), manifest);
    manifest.version = None;
    assert_eq!(write_and_read(&manifest).unwrap(), manifest);
}

#[test]
fn a_file_names_one_of_its_packs_archives() {
    let mut manifest = release("3");
    let mut pack = pack_with("a.txt");
    pack.earlier_archives = vec![pack.archive.clone()];
    pack.earlier_archives[0].release_tag = "v1".to_owned();
    pack.files[0].earlier_archive = Some(0);
    assert_eq!(pack.archive_of(&pack.files[0]).release_tag, "v1");
    manifest.packs = vec![pack];
    assert_eq!(write_and_read(&manifest).unwrap(), manifest);
    manifest.packs[0].files[0].earlier_archive = Some(1);
    assert!(write_and_read(&manifest).is_err());
}

#[test]
fn a_pack_takes_the_room_of_its_files() {
    let mut pack = pack_with("a.txt");
    pack.files.extend(pack_with("b.txt").files);
    assert_eq!(pack.unpacked_size(), 6);
}

#[test]
fn a_release_manifest_cannot_name_a_file_outside_the_engine_folder() {
    for path in ["../a", "a/../../b", "/etc/a", "C:/a", "a\\b", "", "a//b"] {
        let mut manifest = release("1");
        manifest.packs = vec![pack_with(path)];
        assert!(write_and_read(&manifest).is_err(), "{path}");
    }
}

#[test]
fn a_release_manifest_cannot_use_a_hash_that_is_not_one() {
    for hash in ["../a", "", &"a".repeat(63), &"g".repeat(64)] {
        let mut manifest = release("1");
        manifest.launcher.sha256 = hash.to_owned();
        assert!(write_and_read(&manifest).is_err(), "{hash}");
    }
}

#[test]
fn release_versions_compare_as_numbers() {
    let version = |text: &str| Some(text.parse::<Version>().unwrap());
    assert!(version("0.1.9") < version("0.1.10"));
    assert!(None < version("0.1.1"));
    assert!(version("0.2.0") > version("0.1.10"));
    for text in ["1.", ".1", "1..2", "a", "-1", "+1", "1 ", "99999999999"] {
        assert!(text.parse::<Version>().is_err(), "{text}");
    }
}

#[test]
fn a_launcher_refuses_a_manifest_of_another_schema_and_says_so() {
    let error = ReleaseManifest::parse(br#"{"schema_version": 2}"#).unwrap_err();
    assert_eq!(error.code, ErrorCode::Unsupported);
}
