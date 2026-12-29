//! `asset_import` with real files: this program has the cooker that it starts.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_agent::asset_import::AssetImport;
use plana_agent::{EditSource, EditorCommands};
use plana_core::asset_path::PrefabPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::History;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::uuid::Uuid;
use plana_physics::queries::{Physics, Raycast};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_world::components::Mesh;
use tempfile::TempDir;

use crate::content;
use crate::fbx::CHARACTER;

const MANNEQUIN: &str = "models/ual_mannequin/ual_mannequin.glb";
const CAMERA: &str = "editor/models/editor_camera/editor_camera.gltf";
const CAMERA_BUFFER: &str = "editor/models/editor_camera/editor_camera.bin";
const MANIFEST: &str = "cooked/asset_manifest.json";

/// A game without any content, and a folder from which files are imported into it.
pub struct Session {
    commands: EditorCommands,
    game: TempDir,
    pub downloads: TempDir,
}

impl Session {
    pub fn new() -> Self {
        let game = tempfile::tempdir().unwrap();
        let mut config = RuntimeConfig {
            asset_cooker: Some(env!("CARGO_BIN_EXE_plana_cooker").into()),
            hot_reload: false,
            ..RuntimeConfig::default()
        };
        config.files.content_root = Some(content());
        config.files.game_content_root = Some(game.path().to_owned());
        let mut runtime = Runtime::new(config, None).unwrap();
        runtime.open_empty_scene("import").unwrap();
        Self {
            commands: EditorCommands::new(runtime, History::new(History::DEFAULT_CAPACITY)),
            game,
            downloads: tempfile::tempdir().unwrap(),
        }
    }

    fn copy(&self, file: &str, name: &str) -> PathBuf {
        let copy = self.downloads.path().join(name);
        std::fs::copy(content().join(file), &copy).unwrap();
        copy
    }
    fn write(&self, name: &str, text: &str) -> PathBuf {
        let file = self.downloads.path().join(name);
        std::fs::write(&file, text).unwrap();
        file
    }
    fn in_game(&self, path: &str) -> PathBuf {
        self.game.path().join(path)
    }
    fn is_in_game(&self, path: &str) -> bool {
        self.in_game(path).is_file()
    }
    fn read_json(&self, path: &str) -> Json {
        Json::parse(&std::fs::read(self.in_game(path)).unwrap()).unwrap()
    }

    /// As the engine does it when a source file changes.
    fn cook_changed(&self) {
        let cooked = Command::new(env!("CARGO_BIN_EXE_plana_cooker"))
            .arg("--content")
            .arg(self.game.path())
            .arg("--output")
            .arg(self.game.path().join("cooked"))
            .args(["--prefix", "game://", "--while-running", "--json"])
            .output()
            .unwrap();
        assert!(
            cooked.status.success(),
            "{}",
            String::from_utf8_lossy(&cooked.stderr)
        );
    }

    pub fn call(&mut self, command: &str, params: Json) -> Result<Json> {
        self.commands.invoke(command, &params, &EditSource::Person)
    }
    fn import(&mut self, source: &Path) -> Result<Json> {
        let source = source.to_str().unwrap();
        self.call("asset_import", json_object! { "source_path": source })
    }
    fn import_to(&mut self, source: &Path, target: &str) -> Result<Json> {
        let source = source.to_str().unwrap();
        self.call(
            "asset_import",
            json_object! { "source_path": source, "target": target },
        )
    }
}

fn count(answer: &Json, cooked: &str) -> u64 {
    answer["cooked"][cooked].as_u64().unwrap()
}

#[test]
fn a_sound_is_cooked_under_the_path_that_its_cue_names() {
    let mut session = Session::new();
    let blip = session.copy("audio/blip.wav", "Blip Sound.wav");
    let answer = session.import(&blip).unwrap();
    let key = "game://audio/blip_sound.wav";
    assert_eq!(answer["asset"].as_str(), Some(key));
    assert!(answer.contains("cooked"));
    assert!(session.is_in_game("audio/blip_sound.wav"));
    let cooked = session.commands.runtime().assets().cooked_path(key);
    assert!(cooked.unwrap().ends_with(".passet"));

    let again = session.import(&blip).unwrap_err();
    assert!(again.message.contains("already exists"), "{again}");
}

#[test]
fn an_image_is_taken_beside_a_material_of_the_same_name() {
    let mut session = Session::new();
    std::fs::create_dir_all(session.in_game("materials")).unwrap();
    std::fs::write(session.in_game("materials/rock.material.json"), "{}").unwrap();
    let rock = session.copy("particles/textures/leaf.png", "rock.png");
    let answer = session.import(&rock).unwrap();
    assert_eq!(answer["asset"].as_str(), Some("game://materials/rock.png"));
    assert!(!answer.contains("prefab"));
    assert!(session.is_in_game("materials/rock.material.json"));
    let answer = session.import_to(&rock, "game://ui/leaf").unwrap();
    assert_eq!(answer["asset"].as_str(), Some("game://ui/leaf.png"));
}

#[test]
fn replacing_takes_the_changed_file_and_keeps_the_prefab_that_a_person_changed() {
    let mut session = Session::new();
    let model = session.copy(MANNEQUIN, "dummy.glb");
    session.import(&model).unwrap();
    let changed = r#"{"schema_version": 5, "scene_name": "dummy", "entities": [{"name": "mine"}]}"#;
    std::fs::write(session.in_game("prefabs/dummy.prefab.json"), changed).unwrap();
    let copied = session.in_game("models/dummy.glb");
    std::fs::write(&copied, "older").unwrap();

    session.import(&model).unwrap_err();
    assert_eq!(std::fs::read(&copied).unwrap(), b"older");
    let source = model.to_str().unwrap();
    let replacing = json_object! { "source_path": source, "replace": true };
    session.call("asset_import", replacing).unwrap();
    assert_eq!(
        std::fs::read(&copied).unwrap(),
        std::fs::read(&model).unwrap()
    );
    let kept = session.read_json("prefabs/dummy.prefab.json");
    assert_eq!(kept, Json::parse(changed.as_bytes()).unwrap());
}

#[test]
fn a_file_that_is_in_the_game_already_is_cooked_where_it_is() {
    let mut session = Session::new();
    let file = session.in_game("models/people/dummy.glb");
    std::fs::create_dir_all(file.parent().unwrap()).unwrap();
    std::fs::copy(content().join(MANNEQUIN), &file).unwrap();
    let answer = session.import(&file).unwrap();
    assert_eq!(
        answer["asset"].as_str(),
        Some("game://models/people/dummy.glb")
    );
    assert!(answer["files"].is_empty());
    let prefab = answer["prefab"].as_str();
    assert_eq!(prefab, Some("game://prefabs/people/dummy.prefab.json"));
    assert!(!session.is_in_game("models/dummy.glb"));
}

#[test]
fn a_dropped_import_takes_its_files_back() {
    let session = Session::new();
    let model = session.copy(MANNEQUIN, "dummy.glb");
    let import = AssetImport::start(session.commands.runtime(), &model, None, false).unwrap();
    assert!(session.is_in_game("models/dummy.glb"));
    drop(import);
    assert!(!session.is_in_game("models/dummy.glb"));
    assert!(!session.is_in_game(MANIFEST));
}

#[test]
fn an_import_that_is_taken_back_keeps_what_was_cooked_meanwhile() {
    const HUM: &str = "game://audio/hum.wav";
    let mut session = Session::new();
    let first = session.copy("audio/blip.wav", "first.wav");
    session.import(&first).unwrap();

    let second = session.copy("audio/blip.wav", "second.wav");
    let import = AssetImport::start(session.commands.runtime(), &second, None, false).unwrap();
    // While that cooks, another source of the game is saved and the engine's recook takes it.
    let hum = session.game.path().join("audio/hum.wav");
    std::fs::copy(content().join("audio/hum.wav"), hum).unwrap();
    session.cook_changed();
    assert!(session.read_json(MANIFEST)["assets"].contains(HUM), "setup");

    // As with Cancel in the dialog, or a file that does not cook.
    drop(import);
    // Not even the next cook brings it back: the record of cooked sources says that nothing changed.
    session.cook_changed();
    assert!(
        session.read_json(MANIFEST)["assets"].contains(HUM),
        "the import that was taken back also took the cooked hum.wav away"
    );
}

#[test]
fn what_the_cooker_left_out_is_passed_on() {
    let mut session = Session::new();
    // One textured triangle whose texture is tiled with KHR_texture_transform, which the cooker does not apply.
    let tiled = r#"{
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "extensionsUsed": ["KHR_texture_transform"],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]}],
        "materials": [{"name": "Tiled", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0,
            "extensions": {"KHR_texture_transform": {"scale": [4, 4]}}}}}],
        "textures": [{"source": 0}],
        "images": [{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="}],
        "buffers": [{"byteLength": 42,
            "uri": "data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIA"}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36},
            {"buffer": 0, "byteOffset": 36, "byteLength": 6}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
            {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}]}"#;
    let file = session.write("tiled.gltf", tiled);
    let answer = session.import(&file).unwrap();
    assert_eq!(count(&answer, "meshes_cooked"), 1);
    let [warning] = answer["cooked"]["warnings"].elements() else {
        panic!("one warning in {}", answer.to_compact_text())
    };
    assert!(warning.as_str().unwrap().contains("KHR_texture_transform"));
}

#[test]
fn a_failure_after_the_cook_leaves_the_manifest_as_it_was() {
    for imports_before in [false, true] {
        let mut session = Session::new();
        if imports_before {
            let blip = session.copy("audio/blip.wav", "blip.wav");
            session.import(&blip).unwrap();
        }
        let before = std::fs::read(session.in_game(MANIFEST)).ok();
        assert_eq!(before.is_some(), imports_before);
        // The folder of the prefab cannot be made.
        std::fs::write(session.in_game("prefabs"), "a file").unwrap();
        let camera = session.copy(CAMERA, "camera.gltf");
        session.copy(CAMERA_BUFFER, "editor_camera.bin");
        session.import(&camera).unwrap_err();
        assert_eq!(std::fs::read(session.in_game(MANIFEST)).ok(), before);
        assert!(!session.is_in_game("models/camera/camera.gltf"));
    }
}

#[test]
fn a_gltf_comes_with_its_buffer_and_gets_a_prefab_that_can_be_stood_on() {
    let mut session = Session::new();
    let camera = session.copy(CAMERA, "Camera.gltf");
    session.copy(CAMERA_BUFFER, "editor_camera.bin");
    let answer = session
        .import_to(&camera, "game://models/props/camera")
        .unwrap();
    let key = "game://models/props/camera/camera.gltf";
    let prefab = "game://prefabs/props/camera.prefab.json";
    assert_eq!(answer["asset"].as_str(), Some(key));
    assert_eq!(answer["prefab"].as_str(), Some(prefab));
    assert!(count(&answer, "meshes_cooked") >= 1);
    assert_eq!(count(&answer, "skeletons_cooked"), 0);
    assert!(session.is_in_game("models/props/camera/camera.gltf"));
    assert!(session.is_in_game("models/props/camera/editor_camera.bin"));

    let origin = vec![0.0, 0.0, 0.0];
    let spawned = session.call(
        "prefab_spawn",
        json_object! { "path": prefab, "position": origin },
    );
    let spawned = spawned.unwrap();
    let uuid = Uuid::parse(spawned.str_or("uuid", "")).unwrap();
    let runtime = session.commands.runtime_mut();
    let entity = runtime.world.entities().find_by_uuid(uuid).unwrap();
    let mesh = runtime.world.get::<Mesh>(entity).unwrap();
    assert_eq!(mesh.mesh_asset_path.as_deref(), Some(key));
    assert_eq!(runtime.step_frames(2).unwrap(), 2);
    let physics = Physics::of(&runtime.world).unwrap();
    let hit = physics.raycast_closest(&Raycast {
        origin: WorldPosition::new(0.0, 10.0, 0.0),
        direction: Vec3::NEG_Y,
        max_distance_m: 20.0,
        ..Raycast::default()
    });
    assert!(hit.is_some());
}

#[test]
fn a_character_gets_its_skeleton_avatar_and_first_clip() {
    let mut session = Session::new();
    let model = session.copy(MANNEQUIN, "dummy.glb");
    let answer = session.import(&model).unwrap();
    assert!(count(&answer, "skeletons_cooked") >= 1);
    let humanoid = &answer["cooked"]["humanoids"].elements()[0];
    assert!(humanoid["missing_required_bones"].is_empty());

    let world = &mut session.commands.runtime_mut().world;
    let prefab = PrefabPath::new("game://prefabs/dummy.prefab.json");
    let prefab = world.load_prefab(&prefab).unwrap();
    let components = &prefab.entities[0].components;
    let skeleton = "game://models/dummy.glb/skeleton";
    let mesh = &components["SkinnedMesh"];
    assert_eq!(mesh["skeleton_asset_path"].as_str(), Some(skeleton));
    assert!(components.contains("Animator"));
    // The prefab names only the skeleton; the avatar cooked with it, not one guessed from joint names, comes with it.
    let assets = session.commands.runtime().assets();
    let avatar = assets.find_or_load_avatar(skeleton).unwrap();
    assert!(avatar.turned_to_engine_forward);
}

#[test]
fn a_file_that_does_not_cook_leaves_nothing_behind() {
    let mut session = Session::new();
    let broken = session.write("broken.glb", "not a glb");
    let error = session.import(&broken).unwrap_err();
    assert!(error.message.contains("plana_cooker"), "{error}");
    assert!(!session.is_in_game("models/broken.glb"));
    assert!(!session.is_in_game("prefabs/broken.prefab.json"));
}

#[test]
fn an_fbx_comes_with_the_image_that_it_names() {
    let mut session = Session::new();
    let walk = session.write("Walk.fbx", CHARACTER);
    session.copy("particles/textures/leaf.png", "cloth.png");
    let answer = session.import(&walk).unwrap();
    assert_eq!(
        answer["asset"].as_str(),
        Some("game://models/walk/walk.fbx")
    );
    assert_eq!(
        answer["prefab"].as_str(),
        Some("game://prefabs/walk.prefab.json")
    );
    assert_eq!(count(&answer, "textures_cooked"), 1);
    assert!(session.is_in_game("models/walk/walk.fbx"));
    assert!(session.is_in_game("models/walk/textures/cloth.png"));
}

#[test]
fn an_fbx_of_motion_alone_gets_no_prefab() {
    let mut session = Session::new();
    let mesh_link = r#"C: "OO", 6, 3"#;
    assert!(CHARACTER.contains(mesh_link));
    let bend = session.write("bend.fbx", &CHARACTER.replacen(mesh_link, "", 1));
    let answer = session.import(&bend).unwrap();
    assert!(!answer.contains("prefab"));
    assert_eq!(count(&answer, "animations_cooked"), 1);
    assert!(!session.in_game("prefabs").exists());
}

#[test]
fn the_bones_of_a_character_are_corrected_for_the_next_cook() {
    const MODEL: &str = "game://models/dummy.glb";
    const SIDECAR: &str = "models/dummy.glb.cook.json";
    let mut session = Session::new();
    let model = session.copy(MANNEQUIN, "dummy.glb");
    session.import(&model).unwrap();
    let inspect = json_object! { "model": MODEL, "include_joints": true };
    let set = |session: &mut Session, bones: &str| {
        let bones = Json::parse(bones.as_bytes()).unwrap();
        session.call(
            "humanoid_set_bones",
            json_object! { "model": MODEL, "bones": bones },
        )
    };

    let found = session.call("humanoid_inspect", inspect.clone()).unwrap();
    assert_eq!(found["bones"]["leftHand"].as_str(), Some("hand_l"));
    assert_eq!(found["bones"]["leftToes"].as_str(), Some("ball_l"));
    assert!(found["missing_required_bones"].is_empty());
    assert_eq!(
        found["file"].as_str(),
        Some("game://models/dummy.glb.cook.json")
    );
    assert!(found["set_in_file"].is_empty());
    assert_eq!(found["joints"].elements()[0].as_str(), Some("root"));

    for (bones, problem) in [
        (r#"{"tail": "ball_l"}"#, "tail"),
        (r#"{"leftToes": "NoSuchJoint"}"#, "NoSuchJoint"),
        (r#"{"leftToes": 3}"#, "leftToes"),
        (r#"{"leftToes": "ball_l", "leftFoot": "ball_l"}"#, "both"),
    ] {
        let error = set(&mut session, bones).unwrap_err();
        assert!(error.message.contains(problem), "{error}");
    }
    assert!(!session.is_in_game(SIDECAR));

    std::fs::write(session.in_game(SIDECAR), r#"{"outline_normals": true}"#).unwrap();
    let bones = r#"{"leftToes": "ball_leaf_l", "rightToes": "", "rightFoot": "ball_leaf_r"}"#;
    set(&mut session, bones).unwrap();
    let saved = set(&mut session, r#"{"rightFoot": null}"#).unwrap();
    let expected = json_object! { "leftToes": "ball_leaf_l", "rightToes": "" };
    assert_eq!(saved["set_in_file"], expected);
    assert_eq!(
        session.read_json(SIDECAR)["outline_normals"].as_bool(),
        Some(true)
    );

    // An import of a file that is in the game already cooks it again.
    let file = session.in_game("models/dummy.glb");
    session.import(&file).unwrap();
    let cooked = session.call("humanoid_inspect", inspect).unwrap();
    let bones = &cooked["bones"];
    assert_eq!(bones["leftToes"].as_str(), Some("ball_leaf_l"));
    assert!(!bones.contains("rightToes"));
    assert_eq!(bones["rightFoot"].as_str(), Some("foot_r"));

    set(&mut session, r#"{"leftToes": null, "rightToes": null}"#).unwrap();
    assert!(!session.read_json(SIDECAR).contains("humanoid_bones"));
}

/// A triangle of this height.
fn export_rock(folder: &Path, height: f32) {
    let positions = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, height, 0.0];
    let mut buffer: Vec<u8> = positions.into_iter().flat_map(f32::to_le_bytes).collect();
    buffer.extend([0_u16, 1, 2].into_iter().flat_map(u16::to_le_bytes));
    std::fs::write(folder.join("rock.bin"), buffer).unwrap();
    let text = format!(
        r#"{{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}],
            "nodes": [{{"name": "Rock", "mesh": 0}}],
            "meshes": [{{"name": "Rock", "primitives": [{{"attributes": {{"POSITION": 0}}, "indices": 1}}]}}],
            "buffers": [{{"uri": "rock.bin", "byteLength": 42}}],
            "bufferViews": [{{"buffer": 0, "byteOffset": 0, "byteLength": 36}},
                {{"buffer": 0, "byteOffset": 36, "byteLength": 6}}],
            "accessors": [{{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                "min": [0, 0, 0], "max": [1, {height}, 0]}},
                {{"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}}]}}"#
    );
    std::fs::write(folder.join("rock.gltf"), text).unwrap();
}

#[test]
fn a_model_exported_again_changes_its_shape_and_no_scene_or_prefab() {
    const ROCK: &str = "game://models/props/rock/rock.gltf";
    const SCENE: &str = "game://scenes/yard.scene.json";
    let mut session = Session::new();
    std::fs::create_dir_all(session.in_game("scenes")).unwrap();
    let height = |session: &Session| {
        let mesh = session
            .commands
            .runtime()
            .assets()
            .load_now::<plana_asset::mesh::Mesh>(ROCK);
        mesh.get().unwrap().header.bounds_max[1]
    };
    export_rock(session.downloads.path(), 1.0);
    let rock = session.downloads.path().join("rock.gltf");
    session
        .import_to(&rock, "game://models/props/rock")
        .unwrap();
    let place = Json::parse(
        br#"{"path": "game://prefabs/props/rock.prefab.json", "name": "Rock", "position": [4.0, 0.5, -2.0]}"#,
    );
    session.call("prefab_spawn", place.unwrap()).unwrap();
    session
        .call("scene_save", json_object! { "path": SCENE })
        .unwrap();
    assert!((height(&session) - 1.0).abs() < 1e-6);

    let saved = [
        "scenes/yard.scene/Rock.entity.json",
        "prefabs/props/rock.prefab.json",
    ];
    let saved = saved.map(|file| session.in_game(file));
    let before = saved.each_ref().map(|file| std::fs::read(file).unwrap());
    let folder = session.in_game("models/props/rock");
    export_rock(&folder, 2.0);
    session.import(&folder.join("rock.gltf")).unwrap();
    assert_eq!(
        saved.each_ref().map(|file| std::fs::read(file).unwrap()),
        before
    );

    session
        .call("scene_load", json_object! { "path": SCENE })
        .unwrap();
    let world = &session.commands.runtime().world;
    let rock = world.find_by_name("Rock").unwrap();
    assert_eq!(
        world.expect::<Mesh>(rock).mesh_asset_path.as_deref(),
        Some(ROCK)
    );
    assert!((height(&session) - 2.0).abs() < 1e-6);
}

#[test]
fn the_prefab_of_an_import_shows_the_imported_model() {
    let mut session = Session::new();
    // Names without Latin letters both become "imported".
    let rock = session.copy(MANNEQUIN, "바위.glb");
    let first = session.import(&rock).unwrap();
    assert_eq!(
        first["asset"].as_str(),
        Some("game://models/imported.glb"),
        "setup"
    );
    let prefab = "game://prefabs/imported.prefab.json";
    assert_eq!(first["prefab"].as_str(), Some(prefab), "setup");

    let tree = session.downloads.path().join("나무.fbx");
    std::fs::write(&tree, CHARACTER).unwrap();
    session.copy("particles/textures/leaf.png", "cloth.png");
    let second = session.import(&tree).unwrap();
    let asset = second["asset"].as_str().unwrap();
    assert_eq!(asset, "game://models/imported/imported.fbx", "setup");

    let named = second["prefab"].as_str().unwrap();
    let prefab = session.read_json(named.strip_prefix("game://").unwrap());
    let mesh = &prefab["entities"].elements()[0]["components"]["Mesh"];
    assert_eq!(
        mesh["mesh_asset_path"].as_str(),
        Some(asset),
        "the answer names a prefab of another model"
    );
}
