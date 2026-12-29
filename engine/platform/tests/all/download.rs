use std::io::Write as _;
use std::path::Path;
use std::sync::atomic::AtomicBool;

use plana_core::error::ErrorCode;
use plana_platform::download::{
    download, fetch_size_bytes, fetch_text, sha256_hex, sha256_hex_of_file, unpack_archive,
};

use crate::{put, temporary_folder};

static NEVER: AtomicBool = AtomicBool::new(false);
static AT_ONCE: AtomicBool = AtomicBool::new(true);

#[test]
fn a_hash_matches_the_published_test_vectors() {
    let empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    assert_eq!(sha256_hex(b""), empty);
    let text = b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    let hash = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
    assert_eq!(sha256_hex(text), hash);

    let folder = temporary_folder();
    let file = folder.path().join("file");
    put(&file, text);
    assert_eq!(sha256_hex_of_file(&file).unwrap(), hash);
    assert!(sha256_hex_of_file(&folder.path().join("missing")).is_err());
}

#[test]
fn only_https_addresses_are_downloaded() {
    let folder = temporary_folder();
    let target = folder.path().join("a");
    let text = fetch_text("http://127.0.0.1/list.json", &NEVER).unwrap_err();
    assert_eq!(
        text.message,
        "http://127.0.0.1/list.json is not an https address"
    );
    assert_eq!(
        fetch_size_bytes("file:///etc/hosts").unwrap_err().code,
        ErrorCode::Refused
    );
    assert!(download("ftp://127.0.0.1/a", &target, &NEVER, |_| ()).is_err());
    assert!(!target.exists());
}

#[test]
fn a_server_that_cannot_be_reached_is_not_found() {
    // Nobody listens on the port of a listener that is gone.
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let address = format!("https://{}/list.json", listener.local_addr().unwrap());
    drop(listener);
    let error = fetch_text(&address, &NEVER).unwrap_err();
    assert_eq!(error.code, ErrorCode::NotFound, "{error}");
    assert!(error.message.starts_with(&address), "{error}");
}

fn write_tar_gz(target: &Path) {
    let packed = std::fs::File::create(target).unwrap();
    let mut files = tar::Builder::new(flate2::write::GzEncoder::new(
        packed,
        flate2::Compression::fast(),
    ));
    let mut header = tar::Header::new_gnu();
    header.set_size(4);
    header.set_mode(0o755);
    files
        .append_data(&mut header, "tool/run", b"text".as_slice())
        .unwrap();
    files.into_inner().unwrap().finish().unwrap();
}

fn write_zip(target: &Path, name: &str) {
    let mut files = zip::ZipWriter::new(std::fs::File::create(target).unwrap());
    files
        .start_file(name, zip::write::SimpleFileOptions::default())
        .unwrap();
    files.write_all(b"text").unwrap();
    files.finish().unwrap();
}

#[test]
fn archives_are_unpacked_into_an_emptied_folder() {
    let folder = temporary_folder();
    let (tar, zip) = (
        folder.path().join("tool.tar.gz"),
        folder.path().join("tool.zip"),
    );
    write_tar_gz(&tar);
    write_zip(&zip, "tool/run");
    let out = folder.path().join("out");
    for archive in [tar, zip] {
        put(&out.join("old"), "old");
        unpack_archive(&archive, &out, &NEVER).unwrap();
        assert_eq!(std::fs::read(out.join("tool/run")).unwrap(), b"text");
        assert!(!out.join("old").exists());
        let stopped = unpack_archive(&archive, &out, &AT_ONCE).unwrap_err();
        assert_eq!(stopped.code, ErrorCode::Cancelled);
    }
}

#[test]
fn an_archive_that_cannot_be_unpacked_is_named() {
    let folder = temporary_folder();
    let out = folder.path().join("out");
    for name in ["damaged.tar.gz", "damaged.zip"] {
        let archive = folder.path().join(name);
        put(&archive, "not an archive");
        let error = unpack_archive(&archive, &out, &NEVER).unwrap_err();
        assert!(
            error
                .message
                .starts_with(&format!("cannot unpack {name}: ")),
            "{error}"
        );
    }
    let outside = folder.path().join("outside.zip");
    write_zip(&outside, "../escaped");
    assert!(unpack_archive(&outside, &out, &NEVER).is_err());
    assert!(!folder.path().join("escaped").exists());
}
