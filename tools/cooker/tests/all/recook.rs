//! Source files that change while a game runs: the running engine cooks them and swaps the assets.

use std::f32::consts::FRAC_PI_2;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use plana_asset::format::TextureSlot;
use plana_asset::humanoid::BoneId;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::material::Material;
use plana_asset::texture::Texture;
use plana_core::asset_path::{MaterialPath, MeshPath};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::logging;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::queries::{Physics, Raycast};
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::components::{Camera, MaterialOverride, Mesh, Transform};
use tempfile::TempDir;

use crate::water_flow::{CHANNEL_WATER, channel};
use crate::{content, triangles_model};

const FLOOR: &str = "game://models/floor/floor.gltf";
const PAINT: &str = "game://materials/paint.tga";
const BEEP: &str = "game://sounds/beep.wav";

fn config(engine_content: PathBuf, game_content: Option<PathBuf>) -> RuntimeConfig {
    let mut config = RuntimeConfig {
        asset_cooker: Some(env!("CARGO_BIN_EXE_plana_cooker").into()),
        ..RuntimeConfig::default()
    };
    config.files.content_root = Some(engine_content);
    config.files.game_content_root = game_content;
    config
}

fn write(file: &Path, bytes: impl AsRef<[u8]>) {
    std::fs::create_dir_all(file.parent().unwrap()).unwrap();
    std::fs::write(file, bytes).unwrap();
}

/// The files are looked at and cooked in wall time, beside the frames.
fn step_until(engine: &mut Runtime, mut is_done: impl FnMut(&mut Runtime) -> bool) {
    let deadline = Instant::now() + Duration::from_secs(60);
    while !is_done(engine) {
        assert!(
            Instant::now() < deadline,
            "{}",
            engine.inspect_hot_reload().to_compact_text()
        );
        assert_eq!(engine.step_frames(1).unwrap(), 1);
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// A game that has no cooked asset yet.
struct Session {
    game: TempDir,
    engine: Runtime,
}

/// The folders are there, so that the first files in them are no surprise.
fn make_game() -> TempDir {
    let game = tempfile::tempdir().unwrap();
    for folder in ["models/floor", "materials", "sounds"] {
        std::fs::create_dir_all(game.path().join(folder)).unwrap();
    }
    game
}
fn start(game: &TempDir) -> Runtime {
    open(config(content(), Some(game.path().to_owned()))).unwrap()
}
fn open(config: RuntimeConfig) -> Result<Runtime> {
    let mut engine = Runtime::new(config, None)?;
    engine.open_empty_scene("recook")?;
    Ok(engine)
}

impl Session {
    fn new() -> Self {
        let game = make_game();
        let engine = start(&game);
        Self { game, engine }
    }
    /// `None` on a machine that cannot draw.
    fn with_graphics() -> Option<Self> {
        if !can_tests_draw() {
            return None;
        }
        let game = make_game();
        let mut config = config(content(), Some(game.path().to_owned()));
        let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        config.files.executable_folder = repository.join("target/debug");
        config.platform.window.width = 160;
        config.platform.window.height = 90;
        config.graphics.mode = GraphicsMode::Required;
        config.graphics.validation = true;
        config.graphics.cache_folder =
            Some(Path::new(env!("CARGO_TARGET_TMPDIR")).join("graphics_cache"));
        let engine = open(config).unwrap();
        Some(Self { game, engine })
    }

    fn file(&self, path: &str) -> PathBuf {
        self.game.path().join(path)
    }

    /// A square of 10 m at this height.
    fn write_floor(&self, height_m: f32) {
        let y = height_m;
        let corners = [-5.0, y, -5.0, -5.0, y, 5.0, 5.0, y, 5.0, 5.0, y, -5.0];
        let indices: [u32; 6] = [0, 1, 2, 0, 2, 3];
        write(
            &self.file("models/floor/corners.bin"),
            bytemuck::cast_slice(&corners),
        );
        write(
            &self.file("models/floor/indices.bin"),
            bytemuck::cast_slice(&indices),
        );
        write(
            &self.file("models/floor/floor.gltf"),
            r#"{"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
            "buffers": [{"uri": "corners.bin", "byteLength": 48}, {"uri": "indices.bin", "byteLength": 24}],
            "bufferViews": [{"buffer": 0, "byteLength": 48}, {"buffer": 1, "byteLength": 24}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3",
                "min": [-5, -100, -5], "max": [5, 100, 5]},
                {"bufferView": 1, "componentType": 5125, "count": 6, "type": "SCALAR"}]}"#,
        );
    }

    /// An image of one color.
    fn write_paint(&self, red: u8) {
        self.write_paint_of([red, 0, 0]);
    }
    fn write_paint_of(&self, [red, green, blue]: [u8; 3]) {
        const SIZE: u8 = 4;
        let mut tga = vec![0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, SIZE, 0, SIZE, 0, 24, 0];
        for _ in 0..SIZE * SIZE {
            tga.extend([blue, green, red]);
        }
        write(&self.file("materials/paint.tga"), tga);
    }

    fn write_sound(&self, duration_sec: f32) {
        const SAMPLE_HZ: u32 = 48000;
        let samples = vec![0_u8; (duration_sec * SAMPLE_HZ as f32) as usize * 2];
        let size = samples.len() as u32;
        let mut wav = b"RIFF".to_vec();
        wav.extend((36 + size).to_le_bytes());
        wav.extend(b"WAVEfmt ");
        let one_channel_of_pcm = 0x0001_0001;
        let two_bytes_with_16_bits = 0x0010_0002;
        for value in [
            16,
            one_channel_of_pcm,
            SAMPLE_HZ,
            SAMPLE_HZ * 2,
            two_bytes_with_16_bits,
        ] {
            wav.extend(u32::to_le_bytes(value));
        }
        wav.extend(b"data");
        wav.extend(size.to_le_bytes());
        wav.extend(samples);
        write(&self.file("sounds/beep.wav"), wav);
    }

    fn step_until(&mut self, is_done: impl FnMut(&mut Runtime) -> bool) {
        step_until(&mut self.engine, is_done);
    }
    fn step_until_cooked(&mut self, count: u64) {
        self.step_until(|engine| {
            let cooking = engine.inspect_hot_reload();
            cooking["asset_cooking"]["cooked"].as_u64() == Some(count)
        });
        self.engine.step_frames(1).unwrap();
    }

    fn spawn_floor(&mut self) {
        let world = &mut self.engine.world;
        let floor = world.spawn(Default::default());
        world.insert(floor, Transform::default());
        world.insert(
            floor,
            Collider {
                shape: ColliderShapeKind::StaticTriangleMesh,
                mesh_asset_path: Some(MeshPath::from_text(FLOOR)),
                ..Collider::default()
            },
        );
        self.engine.step_frames(2).unwrap();
    }
}

fn paint(engine: &Runtime) -> Lease<Texture> {
    engine.assets().load_now(PAINT)
}
fn red_of_paint(engine: &Runtime) -> Option<u8> {
    let paint = paint(engine);
    Some(paint.get()?.mips[0].pixels[0])
}

fn floor_height_at(engine: &Runtime, x: f64) -> Option<f64> {
    let physics = Physics::of(&engine.world)?;
    let hit = physics.raycast_closest(&Raycast {
        origin: WorldPosition::new(x, 50.0, 0.25),
        direction: Vec3::NEG_Y,
        max_distance_m: 100.0,
        ..Raycast::default()
    });
    hit.map(|hit| hit.position.y)
}
#[track_caller]
fn check_floor(engine: &Runtime, x: f64, height_m: f64) {
    let height = floor_height_at(engine, x).expect("there is a floor");
    assert!(
        (height - height_m).abs() < 0.01,
        "{height} is not {height_m}"
    );
}

#[test]
fn a_changed_model_and_texture_are_cooked_and_swapped_while_the_game_runs() {
    let mut session = Session::new();
    session.write_floor(1.0);
    session.write_paint(200);
    session.step_until_cooked(2);
    assert_eq!(red_of_paint(&session.engine), Some(200));
    let old_paint = paint(&session.engine);
    session.spawn_floor();
    check_floor(&session.engine, 0.5, 1.0);

    // Only the buffer beside the .gltf changes.
    let gltf = session.file("models/floor/floor.gltf");
    let written = gltf.metadata().unwrap().modified().unwrap();
    session.write_floor(3.0);
    let file = std::fs::File::options().write(true).open(&gltf).unwrap();
    file.set_modified(written).unwrap();
    drop(file);
    session.write_paint(90);
    session.step_until(|engine| {
        floor_height_at(engine, 0.5).is_some_and(|height| height > 2.0)
            && old_paint.state() == LoadState::Unloaded
    });
    check_floor(&session.engine, 0.5, 3.0);
    assert_eq!(red_of_paint(&session.engine), Some(90));

    // A file the cooker refuses keeps the old asset, and a later good one is taken.
    write(&session.file("materials/paint.tga"), [1, 2, 3]);
    session.step_until(|engine| engine.file_problems().contains_key(PAINT));
    let problem = &session.engine.file_problems()[PAINT];
    assert!(problem.contains("not a whole PNG"), "{problem}");
    assert_eq!(red_of_paint(&session.engine), Some(90));
    session.write_paint(30);
    session
        .step_until(|engine| red_of_paint(engine) == Some(30) && engine.file_problems().is_empty());

    // The file beside the image that says what it holds is part of its cook.
    write(
        &session.file("materials/paint.tga.cook.json"),
        r#"{"unrelated_channels": true}"#,
    );
    session.step_until(|engine| {
        let paint = paint(engine);
        paint.get().is_some_and(|paint| paint.header.is_srgb == 0)
    });
}

#[test]
fn a_changed_model_and_texture_replace_what_is_drawn() {
    const PAINTED: &str = "game://materials/painted";
    let Some(mut session) = Session::with_graphics() else {
        return;
    };
    session.write_floor(0.0);
    session.write_paint_of([200, 0, 0]);
    session.step_until_cooked(2);

    let mut painted = Material::default();
    painted.textures[TextureSlot::Emissive] = Some(PAINT.to_owned());
    painted.record.emissive_nits = [50000.0; 3];
    let _in_use = session.engine.assets().add_made(PAINTED, painted);
    let world = &mut session.engine.world;
    let eye = world.spawn("Eye");
    let looking_down = Transform {
        rotation: Quat::from_axis_angle(Vec3::X, -FRAC_PI_2),
        ..Transform::at(0.0, 5.0, 0.0)
    };
    world.insert(eye, looking_down);
    world.insert(eye, Camera::default());
    let floor = world.spawn("Floor");
    world.insert(floor, Transform::default());
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::from_text(FLOOR)),
        ..Mesh::default()
    };
    world.insert(floor, mesh);
    let material = MaterialOverride {
        material_asset_path: Some(MaterialPath::from_text(PAINTED)),
        ..MaterialOverride::default()
    };
    world.insert(floor, material);

    let [red, green, _] = middle_of_picture(&mut session.engine);
    assert!(red > green + 50, "{red} {green}");
    let counts = |engine: &Runtime| {
        let counts = engine.gpu_asset_counts().unwrap();
        (counts.meshes, counts.textures)
    };
    let before = counts(&session.engine);

    session.write_paint_of([0, 200, 0]);
    session.step_until(|engine| {
        let [red, green, _] = middle_of_picture(engine);
        green > red + 50
    });
    assert_eq!(counts(&session.engine), before);

    // Behind the camera.
    session.write_floor(10.0);
    session.step_until(|engine| {
        let [red, green, _] = middle_of_picture(engine);
        green < red + 30
    });
    assert_eq!(counts(&session.engine), before);
}

fn middle_of_picture(engine: &mut Runtime) -> [i32; 3] {
    let picture = engine.draw_picture(true).unwrap();
    let first = (picture.height / 2 * picture.width + picture.width / 2) as usize * 4;
    [0, 1, 2].map(|channel| picture.rgba8[first + channel].into())
}

#[test]
fn a_deleted_source_leaves_a_warning_because_another_computer_has_no_copy() {
    let delete: [fn(&Path, &Path); 2] = [
        |materials, _| std::fs::remove_file(materials.join("paint.tga")).unwrap(),
        |materials, elsewhere| std::fs::rename(materials, elsewhere.join("materials")).unwrap(),
    ];
    for delete in delete {
        let mut session = Session::new();
        session.write_paint(200);
        session.step_until_cooked(1);
        logging::start();
        let was_told = Arc::new(AtomicBool::new(false));
        let told = was_told.clone();
        let _listening = logging::listen(move |message| {
            if message.text.contains(&format!("'{PAINT}' was deleted")) {
                told.store(true, Ordering::Relaxed);
            }
        });
        let elsewhere = tempfile::tempdir().unwrap();
        delete(&session.file("materials"), elsewhere.path());
        session.step_until(|_| was_told.load(Ordering::Relaxed));
        assert_eq!(red_of_paint(&session.engine), Some(200));
    }
}

#[test]
fn humanoid_bones_named_beside_a_model_reach_the_running_game() {
    let mut session = Session::new();
    let model = std::fs::read(content().join("models/ual_mannequin/ual_mannequin.glb")).unwrap();
    write(&session.file("models/dummy.glb"), model);
    let left_toes = |engine: &Runtime| {
        let avatar = engine
            .assets()
            .find_or_load_avatar("game://models/dummy.glb/avatar")?;
        Some(avatar.bones[BoneId::LeftToes as usize].joint_name.clone())
    };
    session.step_until_cooked(1);
    assert_eq!(left_toes(&session.engine).as_deref(), Some("ball_l"));
    write(
        &session.file("models/dummy.glb.cook.json"),
        r#"{"humanoid_bones": {"leftToes": "ball_leaf_l"}}"#,
    );
    session.step_until(|engine| left_toes(engine).as_deref() == Some("ball_leaf_l"));
}

#[test]
fn a_changed_engine_texture_is_cooked_and_swapped() {
    let folder = tempfile::tempdir().unwrap();
    let arrow = folder.path().join("decals/painted_arrow.png");
    let copy = |decal: &str| write(&arrow, std::fs::read(content().join(decal)).unwrap());
    copy("decals/painted_arrow.png");
    let mut engine = Runtime::new(config(folder.path().to_owned(), None), None).unwrap();
    let key = "engine://decals/painted_arrow.png";
    assert_eq!(engine.assets().cooked_path(key), None);
    copy("decals/grime_stain.png");
    step_until(&mut engine, |engine| {
        engine.assets().cooked_path(key).is_some()
    });
}

#[test]
fn a_source_changed_while_nothing_ran_is_cooked_at_the_next_start() {
    let mut session = Session::new();
    session.write_floor(1.0);
    session.write_paint(200);
    session.step_until_cooked(2);

    let Session { game, engine } = session;
    drop(engine);
    let mut tga = std::fs::read(game.path().join("materials/paint.tga")).unwrap();
    tga[18..].fill(90);
    write(&game.path().join("materials/paint.tga"), tga);
    let mut session = Session {
        engine: start(&game),
        game,
    };
    session.step_until_cooked(1);
    assert_eq!(red_of_paint(&session.engine), Some(90));
}

#[test]
fn a_collider_takes_a_whole_model_of_several_meshes() {
    let mut session = Session::new();
    session.write_floor(1.0);
    // The same mesh once more, 20 m to the side and 4 m up. The cooker turns glTF +X to the engine's -X.
    let gltf = session.file("models/floor/floor.gltf");
    let mut model = Json::parse(&std::fs::read(&gltf).unwrap()).unwrap();
    let nodes =
        r#"[{"name": "low", "mesh": 0}, {"name": "high", "mesh": 0, "translation": [20, 4, 0]}]"#;
    model.set("nodes", Json::parse(nodes.as_bytes()).unwrap());
    model.set("scenes", Json::parse(br#"[{"nodes": [0, 1]}]"#).unwrap());
    write(&gltf, model.to_compact_text());
    session.step_until_cooked(1);
    session.spawn_floor();
    check_floor(&session.engine, 0.5, 1.0);
    check_floor(&session.engine, -19.5, 5.0);
}

#[test]
fn a_river_is_baked_again_when_the_model_below_it_changes() {
    const RIVER: &str = "game://water/channel.water.json";
    let mut session = Session::new();
    let model = session.file("models/channel.glb");
    write(&model, triangles_model(&channel()));
    let water = CHANNEL_WATER.replace("models/channel", "models/channel.glb");
    write(&session.file("water/channel.water.json"), water);
    session.step_until_cooked(2);
    let old = session.engine.assets().cooked_path(RIVER);
    assert!(old.is_some());

    let raised = channel().into_iter().map(|corner| corner + Vec3::Y);
    write(&model, triangles_model(&raised.collect::<Vec<_>>()));
    session.step_until(|engine| engine.assets().cooked_path(RIVER) != old);
}

#[test]
fn a_changed_sound_gets_a_new_cooked_file() {
    let mut session = Session::new();
    session.write_sound(0.5);
    session.step_until_cooked(1);
    let old = session.engine.assets().cooked_path(BEEP);
    assert!(old.is_some());
    session.write_sound(2.0);
    session.step_until(|engine| engine.assets().cooked_path(BEEP) != old);
}
