//! What the Editor knows about a content file from the end of its name.

use plana_core::asset_path::PREFAB_SUFFIX;

use crate::names::{PARTICLE_EFFECT_SUFFIX, SCENE_SUFFIX, file_name};

#[expect(
    dead_code,
    reason = "the pictures of the tiles, which read has_picture, are not ported yet"
)]
#[derive(Clone, Copy, Debug)]
pub struct ContentKind {
    /// Lower case.
    pub suffix: &'static str,
    /// String key.
    pub label: &'static str,
    pub style: &'static str,
    /// String key.
    pub icon: &'static str,
    /// It opens as a scene or in a window of its own.
    pub opens: bool,
    /// It can be put into the scene.
    pub places: bool,
    pub has_picture: bool,
}

const fn kind(
    suffix: &'static str,
    label: &'static str,
    style: &'static str,
    icon: &'static str,
) -> ContentKind {
    ContentKind {
        suffix,
        label,
        style,
        icon,
        opens: false,
        places: false,
        has_picture: false,
    }
}
const fn opened_and_placed(kind: ContentKind) -> ContentKind {
    ContentKind {
        opens: true,
        places: true,
        has_picture: true,
        ..kind
    }
}
const fn model(suffix: &'static str) -> ContentKind {
    ContentKind {
        places: true,
        ..kind(
            suffix,
            "editor.asset.model",
            "editor_asset_model",
            "editor.icon.entity_mesh",
        )
    }
}
const fn image(suffix: &'static str) -> ContentKind {
    kind(
        suffix,
        "editor.asset.image",
        "editor_asset_image",
        "editor.icon.plane",
    )
}
const fn sound(suffix: &'static str) -> ContentKind {
    kind(
        suffix,
        "editor.asset.sound",
        "editor_asset_sound",
        "editor.icon.entity_sound",
    )
}
const fn video(suffix: &'static str) -> ContentKind {
    kind(
        suffix,
        "editor.asset.video",
        "editor_asset_image",
        "editor.icon.play",
    )
}

pub const CONTENT_KINDS: &[ContentKind] = &[
    opened_and_placed(kind(
        PREFAB_SUFFIX,
        "editor.asset.prefab",
        "editor_asset_prefab",
        "editor.icon.entity",
    )),
    opened_and_placed(kind(
        PARTICLE_EFFECT_SUFFIX,
        "editor.asset.particle",
        "editor_asset_particle",
        "editor.icon.entity_particles",
    )),
    ContentKind {
        opens: true,
        ..kind(
            SCENE_SUFFIX,
            "editor.asset.scene",
            "editor_asset_scene",
            "editor.icon.entity_environment",
        )
    },
    kind(
        ".material.json",
        "editor.asset.material",
        "editor_asset_material",
        "editor.icon.sphere",
    ),
    sound(".soundcue.json"),
    model(".glb"),
    model(".gltf"),
    model(".vrm"),
    model(".fbx"),
    image(".png"),
    image(".jpg"),
    image(".jpeg"),
    image(".tga"),
    image(".hdr"),
    sound(".wav"),
    sound(".mp3"),
    sound(".flac"),
    video(".mp4"),
    video(".mov"),
    video(".webm"),
    video(".mkv"),
];

pub fn find_content_kind(path: &str) -> Option<&'static ContentKind> {
    let path = path.to_ascii_lowercase();
    CONTENT_KINDS
        .iter()
        .find(|kind| path.ends_with(kind.suffix))
}

/// The file's name without its folder and without the end that says its kind.
pub fn describe_file_name(path: &str) -> &str {
    let name = file_name(path);
    let kept = find_content_kind(name).map(|kind| name.len() - kind.suffix.len());
    kept.map_or(name, |length| &name[..length])
}
