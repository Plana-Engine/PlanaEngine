//! What the engine draws, on a machine with a graphics card or a driver that draws in software.

use std::cell::RefCell;
use std::path::Path;
use std::rc::Rc;
use std::time::{Duration, Instant};

use plana_asset::material::Material;
use plana_core::asset_path::{ColorLutPath, MaterialPath, MeshPath};
use plana_core::error::{Error, ErrorCode};
use plana_core::math::{Vec4, WorldPosition};
use plana_platform::file_system::FileSystem;
use plana_platform::platform::{Platform, PlatformConfig, PlatformMode, WindowPlacement};
use plana_render::Picture;
use plana_render_extract::PostProcess;
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::{FrameRecording, Runtime};
use plana_runtime::shader_cooking::cook_shaders;
use plana_world::components::{Camera, MaterialOverride, Mesh, Transform};

use crate::arena::{ArenaGame, Disk, Play};
use crate::ui_videos::{VIDEO, disk_with_video, intro};

const SIZE: (u32, u32) = (320, 180);

/// `None` on a machine that cannot draw.
pub fn open(disk: Disk, mode: PlatformMode) -> Option<Play> {
    open_with(disk, mode, |_| {})
}
pub fn open_with(
    disk: Disk,
    mode: PlatformMode,
    change: impl FnOnce(&mut RuntimeConfig),
) -> Option<Play> {
    if !can_tests_draw() {
        return None;
    }
    let mut config = disk.config();
    let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    config.files.executable_folder = repository.join("target/debug");
    config.platform.mode = mode;
    config.platform.window.width = SIZE.0;
    config.platform.window.height = SIZE.1;
    config.graphics.mode = match mode {
        PlatformMode::Headless => GraphicsMode::Required,
        PlatformMode::Window => GraphicsMode::InWindow,
    };
    config.graphics.validation = true;
    config.graphics.cache_folder =
        Some(Path::new(env!("CARGO_TARGET_TMPDIR")).join("graphics_cache"));
    config.headless_clock = HeadlessClock::FrameSec(1.0 / 60.0);
    change(&mut config);
    let runtime = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
    let mut play = Play::of(runtime, disk);
    let camera = play.world.spawn("Eye");
    play.world.insert(camera, at(0.0, 1.0, 5.0));
    play.world.insert(camera, Camera::default());
    let ball = play.world.spawn("Ball");
    play.world.insert(ball, at(0.0, 1.0, 0.0));
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::from_text("engine://primitives/sphere")),
        ..Mesh::default()
    };
    play.world.insert(ball, mesh);
    let red = MaterialOverride {
        tint_color: Vec4::new(1.0, 0.0, 0.0, 1.0),
        ..MaterialOverride::default()
    };
    play.world.insert(ball, red);
    assert!(play.has_graphics());
    Some(play)
}

fn at(x: f64, y: f64, z: f64) -> Transform {
    Transform {
        position: WorldPosition::new(x, y, z),
        ..Transform::default()
    }
}

/// The color of the pixel at this part of the width and height.
pub fn color(picture: &Picture, x: f32, y: f32) -> [u8; 3] {
    let column = (x * picture.width as f32) as usize;
    let row = (y * picture.height as f32) as usize;
    let first = (row * picture.width as usize + column) * 4;
    [0, 1, 2].map(|channel| picture.rgba8[first + channel])
}
fn is_red([red, green, blue]: [u8; 3]) -> bool {
    red > green.max(blue)
}

#[test]
fn an_engine_without_a_renderer_takes_no_pictures() {
    let mut play = Play::new();
    play.frames(2);
    assert!(!play.has_graphics());
    let refused = [
        play.draw_picture(true).unwrap_err(),
        play.draw_settled_picture().unwrap_err(),
    ];
    for error in refused {
        assert_eq!(error.code, ErrorCode::Unsupported);
    }
    assert!(play.capture_metadata()["drawn_camera"].is_null());
}

#[test]
fn a_settled_picture_shows_the_world_and_does_not_depend_on_what_was_drawn_before() {
    let Some(mut play) = open(Disk::new(), PlatformMode::Headless) else {
        return;
    };
    play.frames(1);
    let first = play.draw_settled_picture().unwrap();
    assert_eq!((first.width, first.height), SIZE);
    assert!(is_red(color(&first, 0.5, 0.5)), "the ball");
    assert!(!is_red(color(&first, 0.05, 0.05)), "the sky");

    play.set_paused(true);
    play.frames(5);
    let (tick, state) = (play.tick(), play.simulation_state_hash());
    let aside = play.draw_settled_picture_from(&at(4.0, 1.0, 5.0)).unwrap();
    assert!(aside != first, "it was drawn from the camera of the game");
    let is_same = play.draw_settled_picture().unwrap() == first;
    assert!(is_same, "the picture after other frames");
    assert_eq!((play.tick(), play.simulation_state_hash()), (tick, state));

    let known = play.capture_metadata();
    assert_eq!(known["sim_tick"].as_u64(), Some(tick));
    assert_eq!(known["camera"]["name"].as_str(), Some("Eye"));
    assert!(known["drawn_camera"]["position"].is_array());
}

#[test]
fn pictures_that_are_drawn_while_the_game_goes_on_leave_the_same_world_and_renderer() {
    let settle_after = |clock| {
        let change = |config: &mut RuntimeConfig| config.headless_clock = clock;
        let mut play = open_with(Disk::new(), PlatformMode::Headless, change)?;
        play.ask_for_details();
        while play.tick() < 10 {
            play.frames(1);
        }
        let was_drawn = {
            let mut sections = (play.frame_times().recent()).flat_map(|frame| &frame.sections);
            sections.any(|section| section.name == "render.draw")
        };
        assert!(was_drawn);
        Some(play.draw_settled_picture().unwrap())
    };
    let Some(waited_for) = settle_after(HeadlessClock::FrameSec(1.0 / 60.0)) else {
        return;
    };
    let is_same = settle_after(HeadlessClock::RealTime).unwrap() == waited_for;
    assert!(is_same, "the picture after overlapped frames");
}

#[test]
fn a_recording_gets_every_frame_in_even_steps_until_its_sink_fails() {
    let Some(mut play) = open(Disk::new(), PlatformMode::Headless) else {
        return;
    };
    play.frames(1);
    let pictures = Rc::new(RefCell::new(0));
    let count = pictures.clone();
    let start_tick = play.tick();
    play.start_recording_frames(FrameRecording {
        frame_sec: 1.0 / 30.0,
        view: Some(at(0.0, 1.0, 9.0)),
        sink: Box::new(move |picture| {
            assert_eq!((picture.width, picture.height), SIZE);
            *count.borrow_mut() += 1;
            match *count.borrow() {
                4 => Err(Error::new(ErrorCode::IoFailed, "the disk is full")),
                _ => Ok(()),
            }
        }),
    })
    .unwrap();
    play.frames(3);
    assert!(play.is_recording_frames());
    assert_eq!(play.tick() - start_tick, 6);
    play.frames(2);
    assert!(!play.is_recording_frames());
    assert_eq!(*pictures.borrow(), 4);
}

const HUD: &str = "game://ui/hud.ui.json";
const HUD_FILE: &str = r#"{
  "schema_version": 5, "screen": "hud",
  "entities": [
    {"name": "bar", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"}}}
  ]
}"#;

#[test]
fn the_screens_of_the_game_lie_over_the_picture_of_its_camera_alone() {
    let disk = Disk::with_menu();
    disk.write("game/ui/hud.ui.json", HUD_FILE);
    let Some(mut play) = open(disk, PlatformMode::Headless) else {
        return;
    };
    let without = play.draw_settled_picture().unwrap();
    play.load_ui_screen(HUD).unwrap();
    play.frames(1);
    // On the bar, and far from it.
    let is_changed = |picture: &Picture| {
        [(0.07, 0.1), (0.9, 0.5)].map(|(x, y)| color(picture, x, y) != color(&without, x, y))
    };
    let with_hud = play.draw_settled_picture().unwrap();
    assert_eq!(is_changed(&with_hud), [true, false]);
    let from_there = play.draw_settled_picture_from(&at(0.0, 1.0, 5.0)).unwrap();
    assert_eq!(is_changed(&from_there), [false, false]);
}

#[test]
fn a_video_of_the_ui_is_drawn_with_the_picture_that_belongs_to_its_sound() {
    let (disk, game) = disk_with_video(&intro(VIDEO, false, ""));
    let play = open_with(disk, PlatformMode::Headless, |config| {
        config.asset_manifests = game.asset_manifests;
        config.ui.screen = game.ui.screen;
    });
    let Some(mut play) = play else {
        return;
    };
    let mut color_after = |frames| {
        play.frames(frames);
        color(&play.draw_picture(true).unwrap(), 0.08, 0.08)
    };
    let [red, _, blue] = color_after(2);
    assert!(red > 200 && blue < 50, "red {red}, blue {blue}");
    let [red, _, blue] = color_after(40);
    assert!(red < 50 && blue > 200, "red {red}, blue {blue}");
}

#[test]
fn a_picture_shows_a_shader_as_it_was_saved_last_and_a_mistake_in_it_is_told() {
    let disk = Disk::new();
    let engine = disk.folder.path().join("bin");
    let shaders = engine.join("shaders");
    std::fs::create_dir_all(&shaders).unwrap();
    let sources = Path::new(env!("CARGO_MANIFEST_DIR")).join("../render/shaders");
    for file in std::fs::read_dir(sources).unwrap() {
        let file = file.unwrap();
        std::fs::copy(file.path(), shaders.join(file.file_name())).unwrap();
    }
    let play = open_with(disk, PlatformMode::Headless, |config| {
        config.files.executable_folder = engine;
        config.hot_reload = true;
    });
    let Some(mut play) = play else {
        return;
    };
    play.frames(1);
    assert!(play.is_picture_ready());
    assert!(is_red(color(&play.draw_picture(true).unwrap(), 0.5, 0.5)));

    let file = shaders.join("ToneMap.slang");
    let original = std::fs::read_to_string(&file).unwrap();
    let result = "return float4(Srgb, 1.0);";
    assert!(original.contains(result));
    std::fs::write(
        &file,
        original.replace(result, "return float4(0.0, 1.0, 0.0, 1.0);"),
    )
    .unwrap();
    // No frame in between, as in an engine that only answers requests.
    let green = play.draw_picture(true).unwrap();
    assert_eq!(color(&green, 0.5, 0.5), [0, 255, 0]);
    assert!(play.file_problems().is_empty());

    std::fs::write(&file, original + "this is no Slang;").unwrap();
    let after = play.draw_picture(true).unwrap();
    assert_eq!(play.file_problems().len(), 1);
    assert_eq!(color(&after, 0.5, 0.5), [0, 255, 0]);
}

fn paint(color: &str) -> String {
    format!(
        "import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {{
    public __init() {{}}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {{
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = {color};
        return Out;
    }}
}};"
    )
}

#[test]
fn surface_code_of_the_game_is_drawn_and_so_is_its_next_version() {
    const CODE: &str = "game/shaders/glow.slang";
    let disk = Disk::new();
    disk.write(CODE, paint("float4(0.8, 0.0, 0.0, 1.0)"));
    let play = open_with(disk, PlatformMode::Headless, |config| {
        config.hot_reload = true;
    });
    let Some(mut play) = play else {
        return;
    };
    const MATERIAL: &str = "game://materials/glow";
    let material = Material {
        custom_shader: Some("game://shaders/glow.slang".to_owned()),
        ..Material::default()
    };
    let _material = play.assets().add_made(MATERIAL, material);
    let ball = play.world.find_by_name("Ball").unwrap();
    let glowing = MaterialOverride {
        material_asset_path: Some(MaterialPath::from_text(MATERIAL)),
        ..MaterialOverride::default()
    };
    play.world.insert(ball, glowing);
    play.frames(1);
    let middle = |play: &mut Play| color(&play.draw_picture(true).unwrap(), 0.5, 0.5);
    assert!(is_red(middle(&mut play)));

    // From the next frame on the file is watched.
    play.frames(1);
    play.disk.write(CODE, paint("float4(0.0, 0.0, 0.8, 1.0)"));
    play.frames(1);
    let [red, _, blue] = middle(&mut play);
    assert!(blue > red, "red {red}, blue {blue}");
    assert!(play.file_problems().is_empty());

    play.disk.write(CODE, paint("no_color"));
    play.frames(1);
    assert_eq!(play.file_problems().len(), 1);
    let [red, _, blue] = middle(&mut play);
    assert!(blue > red, "the last code that worked still draws");
}

#[test]
fn a_changed_color_table_colors_the_next_picture() {
    const TABLE: &str = "game/looks/night.cube";
    let of_one_color = |color: &str| format!("LUT_3D_SIZE 2\n{}", format!("{color}\n").repeat(8));
    let disk = Disk::new();
    disk.write(TABLE, of_one_color("1 0 0"));
    let play = open_with(disk, PlatformMode::Headless, |config| {
        config.hot_reload = true;
    });
    let Some(mut play) = play else {
        return;
    };
    let eye = play.world.find_by_name("Eye").unwrap();
    let mut look = PostProcess {
        lut_path: Some(ColorLutPath::new("game://looks/night.cube")),
        ..PostProcess::default()
    };
    look.color_grading.enabled = true;
    play.world.insert(eye, look);
    play.frames(1);
    let middle = |play: &mut Play| color(&play.draw_picture(true).unwrap(), 0.5, 0.5);
    let [red, _, blue] = middle(&mut play);
    assert!(red.saturating_sub(blue) > 100, "red {red}, blue {blue}");

    // From the next frame on the file is watched.
    play.frames(1);
    play.disk.write(TABLE, of_one_color("0 0 1"));
    play.frames(1);
    let [red, _, blue] = middle(&mut play);
    assert!(blue.saturating_sub(red) > 100, "red {red}, blue {blue}");
    assert!(play.file_problems().is_empty());

    play.disk.write(TABLE, "LUT_3D_SIZE 2\n0 0 0\n");
    play.frames(1);
    assert_eq!(play.file_problems().len(), 1);
    let [red, _, blue] = middle(&mut play);
    assert!(
        blue.saturating_sub(red) > 100,
        "the last table that worked is still used"
    );
}

#[test]
fn an_engine_with_cooked_shaders_alone_draws() {
    if !can_tests_draw() {
        return;
    }
    let disk = Disk::new();
    let mut config = disk.config();
    let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    config.files.executable_folder = repository.join("target/debug");
    let engine = disk.folder.path().join("bin");
    let cook = || {
        let files = FileSystem::open(&config.files);
        cook_shaders(&files, &engine.join("shaders/cooked")).unwrap()
    };
    let of_engine = cook();
    disk.write(
        "game/materials/beside_its_material.slang",
        paint("float4(1.0)"),
    );
    // What packages never hold need not even be Slang.
    disk.write("engine/editor/preview.slang", "not Slang");
    disk.write("game/local/mine.slang", "not Slang");
    assert_eq!(cook(), of_engine + 1);
    let play = open_with(disk, PlatformMode::Headless, |config| {
        config.files.executable_folder = engine;
    });
    if let Some(mut play) = play {
        assert!(is_red(color(&play.draw_picture(true).unwrap(), 0.5, 0.5)));
    }
}

#[test]
fn a_window_shows_the_game() {
    let window = PlatformConfig {
        mode: PlatformMode::Window,
        ..PlatformConfig::default()
    };
    if let Err(error) = Platform::new(window) {
        println!("SKIP: {error}");
        return;
    }
    let Some(mut play) = open(Disk::new(), PlatformMode::Window) else {
        return;
    };
    // Until the renderer is ready the window shows the UI alone. A slow build machine compiles the shaders on the CPU
    // meanwhile.
    let started = Instant::now();
    while !play.is_picture_ready() {
        assert!(started.elapsed() < Duration::from_secs(240));
        play.frames(1);
    }
    let ball = play.world.spawn("Second ball");
    play.world.insert(ball, at(1.0, 1.0, 0.0));
    play.frames(5);
    let picture = play.draw_picture(true).unwrap();
    assert!(is_red(color(&picture, 0.5, 0.5)));

    let whole = play.platform().window_placement().unwrap();
    for (width, height) in [(1, 1), (3, 701), (999, 1), (333, 77)] {
        let placement = WindowPlacement {
            width,
            height,
            ..whole
        };
        play.platform().set_window_placement(placement);
        play.frames(5);
    }
    play.platform().set_window_placement(whole);
    play.frames(5);
    let picture = play.draw_picture(true).unwrap();
    assert!(is_red(color(&picture, 0.5, 0.5)));
}
