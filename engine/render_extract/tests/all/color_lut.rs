use plana_core::asset_path::ColorLutPath;
use plana_platform::files::MemoryFiles;
use plana_render_extract::{ColorLutCache, parse_cube_lut};

const CORNERS: &str = "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";

#[test]
fn a_cube_file_becomes_a_strip_of_slices() {
    let text = format!(
        "# test\nTITLE \"t\"\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n{CORNERS}"
    );
    let (size, strip) = parse_cube_lut(&text).unwrap();
    assert_eq!((size, strip.len()), (2, 32));
    assert_eq!(strip[12..15], [255, 0, 255]);
    assert_eq!(strip[16..19], [0, 255, 0]);
}

#[test]
fn a_damaged_cube_file_is_refused_with_the_reason() {
    let flat_domain = format!("LUT_3D_SIZE 2\nDOMAIN_MAX 0 0 0\n{CORNERS}");
    for (text, reason) in [
        ("LUT_3D_SIZE 2\n0 0 0\n", "rows, expected 8"),
        ("LUT_1D_SIZE 4\n0 0 0\n", "1D"),
        ("LUT_3D_SIZE 2\n0 0 zero\n", "data row"),
        ("LUT_3D_SIZE 2\nDOMAIN_MAX 2 2 2\n", "from 0 to 1"),
        ("0 0 0\n", "missing LUT_3D_SIZE"),
        ("LUT_3D_SIZE 65\n", "LUT_3D_SIZE must be"),
        ("LUT_3D_SIZE 2\nDOMAIN_MIN 0 0\n", "DOMAIN_MIN"),
        (&flat_domain, "from 0 to 1"),
    ] {
        let error = parse_cube_lut(text).unwrap_err().to_string();
        assert!(error.contains(reason), "{text}: {error}");
    }
}

#[test]
fn a_missing_or_damaged_file_leaves_the_picture_as_it_is() {
    let files = MemoryFiles::default();
    files.set(
        "engine://looks/identity.cube",
        format!("LUT_3D_SIZE 2\n{CORNERS}"),
    );
    files.set("engine://looks/broken.cube", "LUT_3D_SIZE 2\n0 0 0\n");
    let mut cache = ColorLutCache::default();
    let mut read = |path| cache.read(&files, &ColorLutPath::new(path), 0);
    let lut = read("engine://looks/identity.cube").unwrap();
    assert_eq!((lut.size, lut.revision), (2, 1));
    assert_eq!(read("engine://looks/broken.cube"), None);
    assert_eq!(read("engine://looks/missing.cube"), None);
}

#[test]
fn a_file_is_read_again_when_content_on_disk_changed() {
    let path = ColorLutPath::new("engine://looks/warm.cube");
    let write = |files: &MemoryFiles, first_red| {
        let rows = CORNERS.replacen('0', first_red, 1);
        files.set(path.as_str(), format!("LUT_3D_SIZE 2\n{rows}"));
    };
    let files = MemoryFiles::default();
    write(&files, "0");
    let mut cache = ColorLutCache::default();
    let first = cache.read(&files, &path, 0).unwrap();
    // Another file changed.
    assert_eq!(cache.read(&files, &path, 1), Some(first));
    write(&files, "1");
    let second = cache.read(&files, &path, 2).unwrap();
    assert_eq!((second.revision, second.strip_rgba8[0]), (2, 255));
}
