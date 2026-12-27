use std::path::PathBuf;
use std::time::{Duration, Instant};

use plana_agent::EditSource;
use plana_agent::picture_file::read_png;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_editor::shell_view::EditorShell;
use plana_platform::input::KeyCode;

use crate::yard::{POST, Yard};

impl Yard {
    /// With what the Editor adds to the last status.
    fn status_bar(&self) -> String {
        let editor = self.editor.borrow();
        let shell = editor.shell().views().resource::<EditorShell>();
        shell.expect("the shell has a view").status.clone()
    }
    fn captures(&self, prefix: &str, extension: &str) -> Vec<PathBuf> {
        let Ok(folder) = std::fs::read_dir(self.folder.path().join("capture")) else {
            return Vec::new();
        };
        let files = folder.map(|file| file.unwrap().path());
        let is_asked = |file: &PathBuf| {
            let name = file.file_name().unwrap().to_string_lossy();
            name.starts_with(prefix) && name.ends_with(extension)
        };
        files.filter(is_asked).collect()
    }
}

#[test]
fn without_a_renderer_the_person_is_told_why_there_is_no_picture() {
    let mut yard = Yard::new();
    yard.press(KeyCode::F11, &[KeyCode::LeftShift]);
    assert!(
        yard.status().starts_with("Capture failed: "),
        "{}",
        yard.status()
    );
    yard.press(KeyCode::F12, &[KeyCode::LeftShift]);
    assert!(
        yard.status().starts_with("Recording failed: "),
        "{}",
        yard.status()
    );
    assert!(!yard.commands.is_recording());
}

#[test]
fn the_toolbar_captures_the_view_and_records_it_until_the_second_click() {
    let Some(mut yard) = Yard::drawing() else {
        return;
    };
    yard.click("toolbar_capture");
    yard.step(1);
    let pictures = yard.captures("screenshot_", ".png");
    assert_eq!(pictures.len(), 1, "{}", yard.status());
    let picture = read_png(&pictures[0]).unwrap();
    let view = yard.commands.runtime().game_view_size();
    let size = Vec2::new(picture.width as f32, picture.height as f32);
    assert!((size - view).length() < 2.0);

    yard.click("toolbar_record");
    assert!(yard.commands.is_filming());
    assert!(yard.commands.runtime().is_paused());
    assert!(yard.status_bar().contains("Recording"));
    yard.step(5);
    yard.click("toolbar_record");
    yard.step(1);
    assert!(!yard.commands.is_filming());
    let deadline = Instant::now() + Duration::from_secs(60);
    while yard.commands.is_recording() && Instant::now() < deadline {
        std::thread::sleep(Duration::from_millis(20));
        yard.step(1);
    }
    yard.step(1);
    assert_eq!(yard.captures("yard_", ".png").len(), 1, "{}", yard.status());
}

#[test]
fn the_panels_are_in_the_picture_that_an_agent_takes() {
    let Some(mut yard) = Yard::drawing() else {
        return;
    };
    let capture = |yard: &mut Yard, name: &str| {
        let params = json_object! { "Path": format!("capture/{name}") };
        let agent = EditSource::Agent("test".to_owned());
        yard.commands
            .invoke("render_capture", &params, &agent)
            .unwrap();
        read_png(&yard.folder.path().join("capture").join(name)).unwrap()
    };
    let before = capture(&mut yard, "before.png");
    assert_eq!((before.width, before.height), (1280, 720));

    // Another page below changes the picture there, and leaves the menus as they were.
    let tab = yard.node("tab_output_log");
    yard.click("tab_output_log");
    let after = capture(&mut yard, "after.png");
    let differs_in = |min: Vec2, max: Vec2| {
        let mut pixels = (min.y as u32..max.y as u32)
            .flat_map(|y| (min.x as u32..max.x as u32).map(move |x| (y * 1280 + x) as usize * 4));
        pixels.any(|at| before.rgba8[at..at + 4] != after.rgba8[at..at + 4])
    };
    assert!(differs_in(tab.min_pixels, tab.min_pixels + tab.size_pixels));
    assert!(!differs_in(Vec2::ZERO, Vec2::new(600.0, 24.0)));
}

#[test]
fn reflections_are_captured_again_when_the_scene_is_edited() {
    let Some(mut yard) = Yard::drawing() else {
        return;
    };
    let captures = |yard: &mut Yard| {
        yard.step(20);
        let report = yard.commands.runtime().inspect_part("render").unwrap();
        report["ReflectionProbes"]["Captures"].as_u64()
    };
    let probe = json_object! { "Transform": Json::object(), "ReflectionProbe": Json::object() };
    yard.run(
        "entity_spawn",
        json_object! { "Name": "Probe", "Components": probe },
    );
    let before = captures(&mut yard);
    assert!(before > Some(0));
    assert_eq!(captures(&mut yard), before);
    yard.move_to(POST, 3.0);
    assert!(captures(&mut yard) > before);
}
