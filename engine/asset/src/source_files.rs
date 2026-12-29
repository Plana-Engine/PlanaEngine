//! The files of a content folder that are cooked, and the files that a cook reads beside them.

use std::path::{Path, PathBuf};

use plana_core::bail;
use plana_core::error::{Result, ResultContext as _};
use plana_core::json::Json;

/// The models that `plana_cooker` reads.
pub const MODEL_EXTENSIONS: [&str; 4] = [".gltf", ".glb", ".vrm", ".fbx"];
const OTHER_EXTENSIONS: [&str; 13] = [
    ".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ies", ".mp4", ".mov", ".webm", ".mkv", ".wav",
    ".mp3", ".flac",
];

pub const MATERIAL_SUFFIX: &str = ".material.json";
pub const TERRAIN_SUFFIX: &str = ".terrain.json";
pub const TERRAIN_HEIGHTS_SUFFIX: &str = ".terrain.heights.png";
pub const TERRAIN_LAYERS_SUFFIX: &str = ".terrain.layers.png";
pub const SEA_SHORE_SUFFIX: &str = ".shore.json";
pub const WATER_FLOW_SUFFIX: &str = ".water.json";
/// Behind the name of a model or an image, it names the file beside it that says what the source does not.
pub const SIDECAR_SUFFIX: &str = ".cook.json";

/// A `*` stands for any part of one name.
const ENGINE_FILES: [&str; 21] = [
    "models/pbr_test_kit/pbr_test_kit.gltf",
    "models/mpfb2_human/mpfb2_human.glb",
    "models/ual_mannequin/ual_mannequin.glb",
    "models/vroid_sample_a/vroid_sample_a.vrm",
    "models/toon_test_kit/toon_test_kit.gltf",
    "models/lookdev_kit/lookdev_kit.gltf",
    "models/pbr_material_kit/pbr_material_kit.gltf",
    "models/explosion_debris/explosion_debris.gltf",
    "models/campfire/campfire.gltf",
    "editor/models/editor_camera/editor_camera.gltf",
    "editor/ui/images/*.png",
    "decals/*.png",
    "particles/textures/*.png",
    "materials/*/*.png",
    "materials/*/*.glb",
    "materials/*/*.material.json",
    "lights/cookies/*.png",
    "ui/input_prompts/*/*.png",
    "lights/ies/*.ies",
    "skies/*.png",
    "skies/*/*.hdr",
];

/// Whether the file is of the kind that the suffix stands for, in any case. The suffix alone is no name.
pub fn has_suffix(name: &str, suffix: &str) -> bool {
    name.len() > suffix.len() && name.to_ascii_lowercase().ends_with(suffix)
}

/// ".glb" for "models/Hero.GLB"; empty when the name has none.
pub fn lower_extension(path: &Path) -> String {
    path.extension()
        .map(|extension| format!(".{}", extension.to_string_lossy().to_ascii_lowercase()))
        .unwrap_or_default()
}

/// The path is the one inside the game's content folder.
pub fn is_cooked_game_file(path: &str) -> bool {
    let is_part_of_another = [TERRAIN_HEIGHTS_SUFFIX, TERRAIN_LAYERS_SUFFIX];
    if ["local/", "cooked/"]
        .iter()
        .any(|start| path.starts_with(start))
        || is_part_of_another.iter().any(|end| path.ends_with(end))
    {
        return false;
    }
    let cooked = [
        MATERIAL_SUFFIX,
        WATER_FLOW_SUFFIX,
        SEA_SHORE_SUFFIX,
        TERRAIN_SUFFIX,
    ];
    let extension = lower_extension(Path::new(path));
    cooked.iter().any(|end| path.ends_with(end))
        || MODEL_EXTENSIONS.contains(&extension.as_str())
        || OTHER_EXTENSIONS.contains(&extension.as_str())
}

/// Whether games read only what the cooker makes of such a file, or no longer need it once its model is cooked.
pub fn is_only_read_cooked(path: &str) -> bool {
    is_cooked_game_file(path)
        || path.ends_with(SIDECAR_SUFFIX)
        || [".bin", ".png"].contains(&lower_extension(Path::new(path)).as_str())
}

/// The path is the one inside the engine's content folder, which also holds sources that only tests and tools read.
pub fn is_cooked_engine_file(path: &str) -> bool {
    ENGINE_FILES.iter().any(|pattern| matches(pattern, path))
}

/// Whether games read only what the cooker makes of a file of the engine. Its sounds are not cooked.
pub fn is_only_read_cooked_in_engine(path: &str) -> bool {
    let extension = lower_extension(Path::new(path));
    is_cooked_engine_file(path)
        || path.ends_with(SIDECAR_SUFFIX)
        || MODEL_EXTENSIONS.contains(&extension.as_str())
        || [".bin", ".jpg", ".png"].contains(&extension.as_str())
}

fn matches(pattern: &str, path: &str) -> bool {
    let mut names = path.split('/');
    let all_match = pattern.split('/').all(|expected| {
        names
            .next()
            .is_some_and(|name| match expected.split_once('*') {
                None => name == expected,
                Some((start, end)) => {
                    name.len() >= start.len() + end.len()
                        && name.starts_with(start)
                        && name.ends_with(end)
                }
            })
    });
    all_match && names.next().is_none()
}

/// "a b.png" for "a%20b.png"; a "%" without two digits behind it stays.
pub fn decode_percents(uri: &str) -> PathBuf {
    let mut bytes = uri.as_bytes().to_vec();
    let mut at = 0;
    while at + 2 < bytes.len() {
        let digit = |byte: u8| char::from(byte).to_digit(16);
        if bytes[at] == b'%'
            && let (Some(high), Some(low)) = (digit(bytes[at + 1]), digit(bytes[at + 2]))
        {
            bytes.splice(at..at + 3, [(high * 16 + low) as u8]);
        }
        at += 1;
    }
    PathBuf::from(String::from_utf8_lossy(&bytes).into_owned())
}

/// The files a .gltf names, relative to it as written.
pub fn list_gltf_files(gltf: &[u8]) -> Result<Vec<PathBuf>> {
    let root = Json::parse(gltf).context("the .gltf is not JSON")?;
    if !root.is_object() {
        bail!("the .gltf is not a JSON object");
    }
    let mut files = Vec::new();
    for item in ["buffers", "images"]
        .iter()
        .flat_map(|list| root[list].elements())
    {
        let Some(uri) = item["uri"].as_str().filter(|uri| !uri.starts_with("data:")) else {
            continue;
        };
        let file = decode_percents(uri);
        if !files.contains(&file) {
            files.push(file);
        }
    }
    Ok(files)
}
