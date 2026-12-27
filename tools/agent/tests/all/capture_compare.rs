//! Pictures as render_capture leaves them, before and after an edit.

use plana_agent::picture_file::{read_png, save_png};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_render::Picture;

use crate::engine::TestEngine;

const BEFORE: &str = "capture/before.png";
const AFTER: &str = "capture/after.png";

fn gray(width: u32, height: u32) -> Picture {
    Picture {
        width,
        height,
        rgba8: vec![100; (width * height * 4) as usize],
    }
}

fn metadata() -> Json {
    Json::parse(
        br#"{
            "Version": 2, "Scene": "engine://scenes/sandbox.scene.json", "FixedTickHz": 60, "TimeSec": 1.0,
            "Sequences": [], "Tuning": {"render": {"VisualizationMode": "Lit", "BloomIntensity": 0.5}},
            "DrawnCamera": {
                "Position": [0, 1.5, 4], "Forward": [0, 0, -1], "Up": [0, 1, 0],
                "Orthographic": false, "FovYDeg": 40
            }
        }"#,
    )
    .unwrap()
}

struct Captures {
    engine: TestEngine,
}

impl Captures {
    fn new(before: &Picture) -> Self {
        let captures = Self {
            engine: TestEngine::new(),
        };
        captures.save(BEFORE, before, &metadata());
        captures
    }
    fn save(&self, path: &str, picture: &Picture, metadata: &Json) {
        let files = self.engine.commands.runtime().files();
        let file = files.resolve_mounted_write_path(path).unwrap();
        save_png(&file, picture, Some(metadata)).unwrap();
    }
    fn compare(&mut self, path: &str) -> Result<Json> {
        let params = json_object! { "Before": BEFORE, "After": AFTER, "Path": path };
        self.engine.call("capture_compare", params)
    }
}

#[test]
fn the_changed_part_is_shown_before_after_and_as_a_difference() {
    let before = gray(160, 80);
    let mut after = before.clone();
    for y in 30..40 {
        for x in 100..120 {
            after.rgba8[(y * 160 + x) * 4] = 200;
        }
    }
    let mut brighter = metadata();
    brighter
        .entry("Tuning")
        .entry("render")
        .set("BloomIntensity", 0.8);
    let mut captures = Captures::new(&before);
    captures.save(AFTER, &after, &brighter);

    let answer = captures.compare("capture/sheet.png").unwrap();
    assert!(!answer.contains("Warning"));
    let ratio = answer.get("ChangedPixelRatio").as_f64();
    assert_eq!(ratio, Some(200.0 / (160.0 * 80.0)));
    let settings = answer.get("ChangedSettings");
    assert_eq!(settings.members().len(), 1);
    let bloom = settings.get("Tuning.render.BloomIntensity");
    assert_eq!(bloom.get("After").as_f64(), Some(0.8));

    // The measures of the C++ engine for the same two pictures.
    let near = |key: &str, expected: f64| {
        let measured = answer.get(key).as_f64().unwrap();
        assert!((measured - expected).abs() < 1e-9, "{key} {measured}");
    };
    near("Rmse", 0.024_509_803_921_568_575);
    near("Ssim", 0.988_303_200_248_991_1);

    let part = |key: &str| answer.get("ShownPart").get(key).as_u32().unwrap();
    let (left, top, width, height) = (part("X"), part("Y"), part("Width"), part("Height"));
    assert!(left <= 100 && left + width >= 120, "{left} {width}");
    assert!(top <= 30 && top + height >= 40, "{top} {height}");
    let sheet = read_png(answer.get("Path").as_str().unwrap().as_ref()).unwrap();
    assert_eq!((sheet.width, sheet.height), (width * 3 + 16, height));
    let red = |cell: u32| {
        let x = cell * (width + 8) + 110 - left;
        sheet.rgba8[(((35 - top) * sheet.width + x) * 4) as usize]
    };
    assert_eq!([red(0), red(1), red(2)], [100, 200, 255]);
}

#[test]
fn an_edit_that_changed_nothing_is_told_from_a_weak_one() {
    let before = gray(64, 32);
    let mut captures = Captures::new(&before);
    captures.save(AFTER, &before, &metadata());
    let answer = captures.compare("capture/sheet.png").unwrap();
    let warning = answer.str_or("Warning", "");
    assert!(warning.contains("did not reach this picture"), "{warning}");
    assert!(captures.compare(BEFORE).is_err());

    let mut after = before.clone();
    for pixel in after.rgba8.as_chunks_mut::<4>().0 {
        pixel[..3].fill(105);
    }
    captures.save(AFTER, &after, &metadata());
    let answer = captures.compare("capture/sheet.png").unwrap();
    let warning = answer.str_or("Warning", "");
    assert!(warning.contains("at most 5 of 255"), "{warning}");
}

#[test]
fn captures_that_differ_in_more_than_the_edit_are_refused() {
    let mut captures = Captures::new(&gray(64, 32));
    let mut assert_refused = |picture: Picture, change: &dyn Fn(&mut Json), expected: &str| {
        let mut changed = metadata();
        change(&mut changed);
        captures.save(AFTER, &picture, &changed);
        let error = captures.compare("capture/sheet.png").unwrap_err();
        assert!(error.message.contains(expected), "{error}");
    };
    let same = || gray(64, 32);
    let other_scene = |changed: &mut Json| changed.set("Scene", "engine://scenes/day.scene.json");
    assert_refused(same(), &other_scene, "- Scene: ");
    let later = |changed: &mut Json| changed.set("TimeSec", 1.5);
    assert_refused(same(), &later, "sim_step Frames=60,");
    let moved = |changed: &mut Json| {
        let position = vec![0.0, 1.5, 4.1];
        changed.entry("DrawnCamera").set("Position", position);
    };
    assert_refused(same(), &moved, "- camera: ");
    let from_a_view = |changed: &mut Json| changed.set("View", Json::object());
    assert_refused(same(), &from_a_view, "- camera: ");
    let wireframe = |changed: &mut Json| {
        let render = changed.entry("Tuning").entry("render");
        render.set("VisualizationMode", "Wireframe");
    };
    assert_refused(same(), &wireframe, "- VisualizationMode: ");
    let larger = "- image size: 64x32 vs 64x40";
    assert_refused(gray(64, 40), &|_| {}, larger);
    let without_place = |changed: &mut Json| {
        changed.remove("TimeSec");
        changed.set("DrawnCamera", Json::Null);
    };
    let again = "take it again with render_capture";
    assert_refused(same(), &without_place, again);
}
