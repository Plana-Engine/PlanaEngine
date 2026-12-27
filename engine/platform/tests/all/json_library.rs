use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_platform::files::MemoryFiles;
use plana_platform::json_library::{JsonDocument, JsonLibrary};

#[derive(Debug)]
struct Volume(f64);

impl JsonDocument for Volume {
    const NAME: &str = "Volume";
    fn parse(root: &Json, _path: &str) -> Result<Self> {
        let volume = root.get("Volume").as_f64();
        volume.map(Self).ok_or_else(|| Error::invalid("no Volume"))
    }
    fn inspect(&self, out: &mut Json) {
        out.set("Volume", self.0);
    }
}

#[test]
fn a_file_is_read_once_and_new_content_replaces_it_only_when_valid() {
    let files = MemoryFiles::default();
    files.set("game://a.json", r#"{"Volume": 1}"#);
    let mut library = JsonLibrary::<Volume>::default();
    let first = library.get_or_load("game://a.json", &files).unwrap();
    files.set("game://a.json", r#"{"Volume": 2}"#);
    let again = library.get_or_load("game://a.json", &files).unwrap();
    assert_eq!((first.0, again.0), (1.0, 1.0));
    assert_eq!(library.take_newly_read_paths(), ["game://a.json"]);
    assert_eq!(library.take_newly_read_paths(), Vec::<String>::new());

    assert!(library.set_json("game://a.json", &json_object! {}).is_err());
    let shown = json_object! { "Path": "game://a.json", "Loaded": true, "Error": "no Volume", "Volume": 1.0 };
    assert_eq!(library.inspect(), vec![shown].into());
    library
        .set_json("game://a.json", &json_object! { "Volume": 3 })
        .unwrap();
    assert_eq!(library.find("game://a.json").unwrap().0, 3.0);
}

#[test]
fn a_missing_file_is_read_when_it_appears_and_an_invalid_one_is_reported() {
    let files = MemoryFiles::default();
    files.set("game://bad.json", "{}");
    let mut library = JsonLibrary::<Volume>::default();
    let ((), logged) = capture(|| {
        assert!(library.get_or_load("game://late.json", &files).is_none());
        assert!(library.get_or_load("game://bad.json", &files).is_none());
        assert!(library.get_or_load("game://bad.json", &files).is_none());
    });
    let texts: Vec<_> = logged.iter().map(|(_, text)| text.as_str()).collect();
    assert_eq!(texts.len(), 2, "each file is reported once: {texts:?}");
    assert_eq!(texts[1], "Volume 'game://bad.json' is invalid: no Volume");
    assert_eq!(library.take_newly_read_paths(), ["game://bad.json"]);

    library.read_appeared_files(&files);
    assert_eq!(library.take_newly_read_paths(), Vec::<String>::new());
    files.set("game://late.json", r#"{"Volume": 1}"#);
    library.read_appeared_files(&files);
    assert_eq!(library.take_newly_read_paths(), ["game://late.json"]);
    assert!(library.find("game://late.json").is_some());
}
