use std::path::PathBuf;

use plana_asset::source_files::{is_cooked_engine_file, is_cooked_game_file, list_gltf_files};

#[test]
fn a_game_cooks_its_models_materials_images_sounds_and_videos() {
    for cooked in [
        "models/rock.glb",
        "models/rock/rock.gltf",
        "ui/Icon.PNG",
        "lights/lamp.ies",
        "materials/wet.stone.material.json",
        "water/stream.water.json",
        "water/beach.shore.json",
        "audio/step.wav",
        "skies/noon.hdr",
        "videos/intro.mp4",
    ] {
        assert!(is_cooked_game_file(cooked), "{cooked}");
    }
    for not_cooked in [
        "scenes/a.scene.json",
        "models/rock.glb.cook.json",
        "models/rock.bin",
        "maps/hill.terrain.heights.png",
        "local/a.png",
        "cooked/a.png",
        "README",
    ] {
        assert!(!is_cooked_game_file(not_cooked), "{not_cooked}");
    }
}

#[test]
fn the_engine_cooks_only_what_games_and_the_editor_show() {
    for cooked in [
        "models/campfire/campfire.gltf",
        "decals/painted_arrow.png",
        "materials/bark/bark.material.json",
    ] {
        assert!(is_cooked_engine_file(cooked), "{cooked}");
    }
    for not_cooked in [
        "models/campfire/bark.png",
        "decals/old/arrow.png",
        "materials/bark.material.json",
        "decals/painted_arrow.png.cook.json",
    ] {
        assert!(!is_cooked_engine_file(not_cooked), "{not_cooked}");
    }
}

#[test]
fn a_gltf_lists_the_files_it_reads() {
    let folder = tempfile::tempdir().unwrap();
    let gltf = folder.path().join("a.gltf");
    let text = r#"{"buffers": [{"uri": "a%20b.bin"}, {"byteLength": 4}],
        "images": [{"uri": "../t.png"}, {"uri": "data:image/png;base64,AA"}, {"uri": "../t.png"}]}"#;
    std::fs::write(&gltf, text).unwrap();
    let files = list_gltf_files(&std::fs::read(&gltf).unwrap()).unwrap();
    assert_eq!(files, [PathBuf::from("a b.bin"), PathBuf::from("../t.png")]);
    std::fs::write(&gltf, "not json").unwrap();
    let error = list_gltf_files(&std::fs::read(&gltf).unwrap()).unwrap_err();
    assert!(error.message.contains("not JSON"), "{error}");
}
