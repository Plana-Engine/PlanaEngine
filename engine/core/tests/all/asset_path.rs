use plana_core::asset_path::{
    AnimationClipPath, AnimationGraph, Behavior, Mesh, PathKind, Prefab, Sequence, Sound, SoundCue,
    Texture, TexturePath, UiScreen, check_form, write_in_code,
};
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::{FieldFilter, FieldValue};

use crate::{message, parse};

fn is_good<K: PathKind>(path: &str) -> bool {
    check_form::<K>(path).is_ok()
}

#[test]
fn a_content_path_names_its_content_root_and_has_the_ending_of_its_kind() {
    assert!(is_good::<Mesh>("engine://models/box/mesh_0"));
    assert!(is_good::<Sound>("game://music/theme.ogg"));
    for path in ["engine://", "game://", "engine://textures\\odd.png"] {
        assert!(!is_good::<Texture>(path), "{path}");
    }
    assert!(message(check_form::<Texture>("textures/odd.png")).contains("is not a texture path"));

    assert!(
        is_good::<SoundCue>("game://audio/door.soundcue.json")
            && !is_good::<SoundCue>("game://audio/door.wav")
    );
    assert!(is_good::<Behavior>("game://behaviors/chaser.behavior.json"));
    assert!(!is_good::<Behavior>("game://behaviors/chaser.json"));
    assert!(is_good::<Sequence>("game://sequences/intro.sequence.json"));
    assert!(!is_good::<Sequence>("game://sequences/intro.json"));
    assert!(is_good::<AnimationGraph>(
        "game://graphs/walk.animgraph.json"
    ));
    assert!(!is_good::<AnimationGraph>("game://graphs/walk.json"));
    assert!(is_good::<Prefab>("game://prefabs/a/b.prefab.json"));
    assert!(!is_good::<Prefab>("game://prefabs/a\\b.prefab.json"));
}

#[test]
fn a_ui_screen_is_not_one_of_the_editor() {
    assert!(
        is_good::<UiScreen>("game://ui/pause_menu.ui.json")
            && is_good::<UiScreen>("engine://ui/pause_menu.ui.json")
    );
    assert!(!is_good::<UiScreen>("game://ui/pause_menu.json"));
    for path in [
        "engine://editor/ui/shell.ui.json",
        "game://editor/ui/tool.ui.json",
    ] {
        assert!(message(check_form::<UiScreen>(path)).contains("Editor UI"));
    }
}

#[test]
fn a_path_field_reads_only_a_path_of_its_kind() {
    let read = |value: Json| AnimationClipPath::from_json(&value, FieldFilter::All);
    let path = read(Json::from("engine://motions/walk")).unwrap();
    assert_eq!(path.as_str(), "engine://motions/walk");
    assert_eq!(
        path.to_json(FieldFilter::All),
        Json::from("engine://motions/walk")
    );
    assert_eq!(
        message(read(Json::from(3))),
        "expected an animation clip path string"
    );
    assert!(message(read(Json::from("motions/walk"))).contains("is not an animation clip path"));
}

#[test]
fn an_optional_path_is_an_empty_text_in_files() {
    type Clip = Option<AnimationClipPath>;
    let read = |value: Json| Clip::from_json(&value, FieldFilter::All);
    assert_eq!(read(Json::from("")).unwrap(), None);
    assert_eq!(read(Json::Null).unwrap(), None);
    assert_eq!(Clip::None.to_json(FieldFilter::All), Json::from(""));
    let walk = read(Json::from("engine://motions/walk")).unwrap();
    assert_eq!(walk.as_deref(), Some("engine://motions/walk"));
    assert!(message(read(Json::from("motions/walk"))).contains("is not an animation clip path"));
    assert_eq!(Clip::schema(), AnimationClipPath::schema());
}

#[test]
fn a_content_file_reads_its_paths_only_in_the_form_of_their_kind() {
    let file = parse(
        r#"{"texture": "engine://particles/textures/smoke", "clips": ["engine://a", "game://b"]}"#,
    );
    let read = |effect: &JsonObjectReader| -> plana_core::error::Result<(TexturePath, Vec<AnimationClipPath>)> {
        Ok((effect.required("texture")?, effect.required("clips")?))
    };
    let (texture, clips) = read_object(&file, "effect.particle.json", read).unwrap();
    assert_eq!(texture.as_str(), "engine://particles/textures/smoke");
    assert_eq!(
        clips,
        [
            AnimationClipPath::new("engine://a"),
            AnimationClipPath::new("game://b")
        ]
    );

    for (text, expected) in [
        (r#"{"texture": ""}"#, "effect.particle.json.texture"),
        (
            r#"{"texture": "particles/textures/smoke"}"#,
            "effect.particle.json.texture",
        ),
        (
            r#"{"texture": "engine://ui/icon.svg"}"#,
            "only the UI draws .svg images",
        ),
        (
            r#"{"texture": "engine://a", "clips": ["engine://a", "b"]}"#,
            "is not an animation clip path",
        ),
    ] {
        let refused = message(read_object(&parse(text), "effect.particle.json", read));
        assert!(refused.contains(expected), "{refused}");
    }
}

#[test]
fn a_path_put_together_at_run_time_names_the_games_own_content() {
    let card = "ace";
    assert_eq!(
        TexturePath::in_game(&format!("ui/cards/{card}")),
        TexturePath::new("game://ui/cards/ace")
    );
}

#[test]
fn code_is_told_the_path_type_that_fits_the_ending() {
    assert_eq!(
        write_in_code("engine://audio/hum.soundcue.json"),
        "SoundCuePath::new(\"engine://audio/hum.soundcue.json\")"
    );
    assert_eq!(
        write_in_code("engine://prefabs/lamp.prefab.json"),
        "PrefabPath::new(\"engine://prefabs/lamp.prefab.json\")"
    );
    assert!(write_in_code("engine://ui/key.png").contains("for a mesh MeshPath::new"));
}
