use std::path::Path;

use plana_core::error::ErrorCode;
use plana_core::json_object;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::files::Files as _;
use plana_platform::pak::{PakSource, read_pak_index, write_pak};

use crate::{put, temporary_folder};

fn source(alias: &str, folder: &Path) -> PakSource {
    PakSource {
        alias: alias.to_owned(),
        folder: folder.to_owned(),
        ..PakSource::default()
    }
}

#[test]
fn a_mounted_pak_reads_the_same_paths_as_the_folders_it_was_packed_from() {
    let root = temporary_folder();
    let (content, cooked) = (root.path().join("content"), root.path().join("cooked"));
    put(&content.join("pak_test/a.scene.json"), r#"{"a":1}"#);
    put(&content.join("pak_test/deep/b.scene.json"), "{}");
    put(&content.join("pak_test/notes.txt"), "0123456789");
    put(&content.join("pak_test/broken.json"), "{\n  \"a\": }");
    put(&content.join("pak_test/source.blend"), "not for the game");
    put(&content.join("pak_test_local/secret.txt"), "local only");
    put(&cooked.join("pak_test_asset.passet"), "cooked bytes");
    let mut engine = source("engine", &content);
    engine.skip_folders = vec!["pak_test_local".to_owned()];
    engine.skip_files.insert("pak_test/source.blend".to_owned());
    let pak = root.path().join("test.pak");
    write_pak(&pak, &[engine, source("cooked", &cooked)]).unwrap();

    let mut files = FileSystem::default();
    files.mount_pak(&pak, 200).unwrap();
    assert_eq!(
        files.read_bytes("engine://pak_test/a.scene.json").unwrap(),
        br#"{"a":1}"#
    );
    assert_eq!(
        files.read_bytes("cooked/pak_test_asset.passet").unwrap(),
        b"cooked bytes"
    );
    assert!(files.exists("cooked://pak_test_asset.passet"));
    for missing in [
        "engine://pak_test_local/secret.txt",
        "engine://pak_test/source.blend",
        "engine://pak_test/missing.txt",
        "engine/../secret.txt",
    ] {
        assert!(!files.exists(missing), "{missing}");
    }
    let scene = files.read_json("engine://pak_test/a.scene.json").unwrap();
    assert_eq!(scene, json_object! { "a": 1 });
    let broken = files
        .read_json("engine://pak_test/broken.json")
        .unwrap_err()
        .message;
    assert!(
        broken.starts_with("'engine://pak_test/broken.json' is not valid JSON: "),
        "{broken}"
    );
    assert!(broken.contains("line 2"), "{broken}");
    assert_eq!(
        files.find_loose_file("engine://pak_test/a.scene.json"),
        None
    );

    let notes = "engine://pak_test/notes.txt";
    assert_eq!(files.find_file_size_bytes(notes), Some(10));
    let mut middle = [0; 3];
    assert_eq!(files.read_range(notes, 2, &mut middle).unwrap(), 3);
    assert_eq!(&middle, b"234");
    let mut rest = [0; 8];
    assert_eq!(files.read_range(notes, 7, &mut rest).unwrap(), 3);
    assert_eq!(&rest[..3], b"789");
    let past_end = files.read_range(notes, 11, &mut rest).unwrap_err();
    assert!(
        past_end
            .message
            .contains("offset 11 is past the end (10 bytes)")
    );

    let (a, b) = (
        "engine://pak_test/a.scene.json",
        "engine://pak_test/deep/b.scene.json",
    );
    assert_eq!(
        files.list_files("engine://pak_test", ".scene.json", false),
        [a]
    );
    assert_eq!(
        files.list_files("engine://pak_test", ".scene.json", true),
        [a, b]
    );

    let loose = root.path().join("loose");
    put(&loose.join("pak_test/a.scene.json"), "loose");
    files.mount_folder("engine", &loose, 300, Access::ReadOnly);
    assert_eq!(files.read_bytes(a).unwrap(), b"loose");
    assert_eq!(
        files.list_files("engine://pak_test", ".scene.json", true),
        [a, b]
    );
}

#[test]
fn a_pak_is_refused_when_it_is_damaged_or_two_sources_give_one_path() {
    let root = temporary_folder();
    let (first, second) = (root.path().join("first"), root.path().join("second"));
    put(&first.join("same.txt"), "first");
    put(&second.join("same.txt"), "second");
    let pak = root.path().join("test.pak");
    let clash = write_pak(&pak, &[source("engine", &first), source("engine", &second)]);
    assert_eq!(
        clash.unwrap_err().message,
        "two sources give 'engine://same.txt'"
    );
    let missing = write_pak(&pak, &[source("engine", &root.path().join("missing"))]);
    assert_eq!(missing.unwrap_err().code, ErrorCode::NotFound);

    write_pak(&pak, &[source("engine", &first)]).unwrap();
    assert_eq!(read_pak_index(&pak).unwrap().len(), 1);
    let bytes = std::fs::read(&pak).unwrap();
    for length in 0..bytes.len() {
        std::fs::write(&pak, &bytes[..length]).unwrap();
        assert!(read_pak_index(&pak).is_err(), "cut at {length}");
    }

    std::fs::write(&pak, "this is not a pak file at all").unwrap();
    let mut files = FileSystem::default();
    let error = files.mount_pak(&pak, 0).unwrap_err();
    assert!(
        error.message.ends_with("is not a .pak: wrong magic"),
        "{error}"
    );
    assert!(files.mount_pak(&root.path().join("absent.pak"), 0).is_err());
}
