use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};

use plana_asset::animation::AnimationClip;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_cooker::animation::cook_animation_data;
use plana_cooker::audio::{
    AudioCookSummary, DEFAULT_BITRATE_KBPS, DecodedAudio, cook_audio_data, cook_audio_file,
    decode_audio,
};
use plana_cooker::glb_writer::GlbWriter;
use plana_cooker::gltf_cook::GltfCookSummary;
use plana_cooker::material::cook_material_data;
use plana_cooker::mesh::{RawMesh, RawVertex, Submesh, cook_mesh_data};
use plana_cooker::skeleton::cook_skeleton_data;
use plana_cooker::texture::{
    DecodedImage, Pixels, TextureSemantic, cook_decoded_texture, cook_image_file, decode_image,
};
use plana_cooker::vmd::{VmdCookOptions, cook_vmd_file};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json_object;
use plana_core::logging::{self, Level};
use plana_core::math::{Mat4, Vec3};
use plana_core::uuid::Uuid;

use crate::{ContentFolder, assert_fails};

const KEY: &str = "engine://models/triangle";
const WITH_MATERIAL: &str = r#"[{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]"#;

#[track_caller]
fn assert_fails_as<T>(result: Result<T>, code: ErrorCode, expected: &str) -> Error {
    let error = assert_fails(result, expected);
    assert_eq!(error.code, code, "{error}");
    error
}

/// A glTF of one triangle.
pub struct Triangle<'a> {
    pub primitives: &'a str,
    /// More top-level members, each ending in a comma.
    pub more: &'a str,
    pub last_index: u16,
}

impl Default for Triangle<'_> {
    fn default() -> Self {
        Self {
            primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 1}]"#,
            more: "",
            last_index: 2,
        }
    }
}

impl Triangle<'_> {
    /// Writes `triangle.gltf` and its buffer.
    pub fn write(&self, folder: &ContentFolder, subfolder: &str) -> PathBuf {
        let positions = [0.0_f32, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0];
        let indices = [0, 1, self.last_index, 0];
        let bytes = [
            bytemuck::cast_slice(&positions),
            bytemuck::cast_slice::<u16, u8>(&indices),
        ];
        folder.write(&format!("{subfolder}/triangle.bin"), bytes.concat());
        let Self {
            primitives, more, ..
        } = self;
        let gltf = format!(
            r#"{{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], {more}
                "nodes": [{{"name": "Tri", "mesh": 0}}], "meshes": [{{"primitives": {primitives}}}],
                "buffers": [{{"uri": "triangle.bin", "byteLength": 44}}],
                "bufferViews": [{{"buffer": 0, "byteOffset": 0, "byteLength": 36}},
                                {{"buffer": 0, "byteOffset": 36, "byteLength": 6}}],
                "accessors": [{{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                               "min": [0, 0, 0], "max": [1, 1, 0]}},
                              {{"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}},
                              {{"bufferView": 0, "componentType": 5126, "count": 3, "type": "SCALAR"}}]}}"#
        );
        folder.write(&format!("{subfolder}/triangle.gltf"), gltf)
    }

    fn cook(&self, folder: &ContentFolder) -> Result<GltfCookSummary> {
        folder.try_cook_model(&self.write(folder, "."), KEY)
    }
}

fn silent_wav(frame_count: u32) -> Vec<u8> {
    let sample_bytes = frame_count * 2;
    let mut wav = b"RIFF".to_vec();
    wav.extend((36 + sample_bytes).to_le_bytes());
    wav.extend(b"WAVEfmt ");
    // 16 bytes of format: PCM, 1 channel, 48000 Hz, 96000 bytes/s, 2 bytes a frame, 16 bits
    wav.extend(
        [16_u32, 1 | 1 << 16, 48000, 96000, 2 | 16 << 16]
            .map(u32::to_le_bytes)
            .concat(),
    );
    wav.extend(b"data");
    wav.extend(sample_bytes.to_le_bytes());
    wav.resize(wav.len() + sample_bytes as usize, 0);
    wav
}

fn cook_sound(input: &Path, output: &Path, key: Option<&str>) -> Result<AudioCookSummary> {
    cook_audio_file(input, output, key, DEFAULT_BITRATE_KBPS, false)
}

#[test]
fn image_decoding_and_texture_cooking_fail_with_the_reason() {
    use ErrorCode::{InvalidData, NotFound};
    assert_fails_as(decode_image(&[]), InvalidData, "empty");
    assert_fails_as(decode_image(&[1, 2, 3, 4]), InvalidData, "");

    let cook = |width, height, bytes: Vec<u8>| {
        let image = DecodedImage {
            width,
            height,
            pixels: Pixels::Rgba8(bytes),
        };
        let semantic = TextureSemantic::LinearData;
        cook_decoded_texture(&image, semantic, Uuid::NIL, true, false)
    };
    assert_fails_as(cook(0, 0, Vec::new()), InvalidData, "zero-sized");
    assert_fails_as(cook(2, 2, vec![1, 2, 3]), InvalidData, "size mismatch");

    let folder = ContentFolder::new();
    let cook_file = |image: &Path| cook_image_file(image, &folder.cooked(), None, true, false);
    let missing = cook_file(&folder.path("missing.png"));
    assert_fails_as(missing, NotFound, "cannot open image");
    let empty = cook_file(&folder.write("empty.png", ""));
    assert_fails_as(empty, InvalidData, "empty");
    let bad = cook_file(&folder.write("bad.png", "not a png"));
    assert_fails_as(bad, InvalidData, "bad.png: ");
}

#[test]
fn audio_decoding_and_cooking_fail_with_the_reason() {
    use ErrorCode::{InvalidData, NotFound};
    let garbage = [1, 2, 3, 4, 5, 6, 7, 8];
    for (bytes, extension, expected) in [
        (&[][..], ".wav", "audio file is empty"),
        (&garbage, ".ogg", "OGG Vorbis"),
        (&garbage, ".wav", "unsupported or damaged"),
        (&silent_wav(0), ".wav", "decoded to no samples"),
    ] {
        assert_fails_as(decode_audio(bytes, extension), InvalidData, expected);
    }
    let cook = |channels, samples| {
        let audio = DecodedAudio { channels, samples };
        cook_audio_data(&audio, Uuid::NIL, DEFAULT_BITRATE_KBPS)
    };
    assert_fails_as(cook(3, vec![0.0; 3]), InvalidData, "got 3 channels");
    assert_fails_as(cook(0, Vec::new()), InvalidData, "1 or 2 channel");

    let folder = ContentFolder::new();
    let (missing, cooked) = (folder.path("missing.wav"), folder.cooked());
    let no_file = cook_sound(&missing, &cooked, None);
    assert_fails_as(no_file, NotFound, "cannot open audio source");
    let bad_key = cook_sound(&missing, &cooked, Some("music/x"));
    assert_fails_as(bad_key, InvalidData, "content root");
    let bad = folder.write("bad.wav", "not audio at all");
    assert_fails(cook_sound(&bad, &cooked, None), "bad.wav: ");
}

/// A folder in the place of the manifest cannot be replaced by a file.
fn block_manifest(folder: &ContentFolder) {
    folder.write("cooked/asset_manifest.json/keep.txt", "x");
}

#[test]
fn a_cook_names_the_cooked_file_or_manifest_it_cannot_write() {
    use ErrorCode::IoFailed;
    let folder = ContentFolder::new();
    let tone = folder.write("tone.wav", silent_wav(480));
    let not_a_folder = folder.write("not_a_folder", "x");
    let cooked = cook_sound(&tone, &not_a_folder, None);
    assert_fails_as(cooked, IoFailed, "failed writing cooked file");
    block_manifest(&folder);
    let cooked = cook_sound(&tone, &folder.cooked(), None);
    assert_fails_as(cooked, IoFailed, "failed writing manifest");
}

#[test]
fn a_gltf_cook_names_the_cooked_file_or_manifest_it_cannot_write() {
    use ErrorCode::IoFailed;
    let folder = ContentFolder::new();
    folder.write("cooked", "a file, not a folder");
    let with_material = Triangle {
        primitives: WITH_MATERIAL,
        more: r#""materials": [{"name": "Red"}],"#,
        ..Triangle::default()
    };
    let cooked = with_material.cook(&folder);
    assert_fails_as(cooked, IoFailed, "Failed writing cooked file");
    let cooked = Triangle::default().cook(&folder);
    let expected = "default material: Failed writing cooked file";
    assert_fails_as(cooked, IoFailed, expected);

    let folder = ContentFolder::new();
    block_manifest(&folder);
    let cooked = Triangle::default().cook(&folder);
    assert_fails_as(cooked, IoFailed, "Failed writing asset_manifest.json");
}

#[test]
fn a_damaged_manifest_fails_every_cook_and_stays_as_it_is() {
    const DAMAGED: &str = r#"{"assets": {"engine://models/other/mesh_0"#;
    let folder = ContentFolder::new();
    let manifest = folder.write("cooked/asset_manifest.json", DAMAGED);
    let model = Triangle::default().cook(&folder);
    assert_fails_as(model, ErrorCode::InvalidData, "is not valid JSON");
    let tone = folder.write("tone.wav", silent_wav(16));
    let sound = cook_sound(&tone, &folder.cooked(), None);
    assert_fails_as(sound, ErrorCode::InvalidData, "is not valid JSON");
    assert_eq!(fs::read_to_string(manifest).unwrap(), DAMAGED);
}

#[test]
fn cooks_running_at_the_same_time_all_end_up_in_the_manifest() {
    const COOK_COUNT: u32 = 16;
    let folder = &ContentFolder::new();
    let key = |index: u32| format!("engine://music/tone_{index}");
    std::thread::scope(|scope| {
        for index in 0..COOK_COUNT {
            scope.spawn(move || {
                let tone = folder.write(&format!("tone_{index}.wav"), silent_wav(480 + index));
                cook_sound(&tone, &folder.cooked(), Some(&key(index))).unwrap();
            });
        }
    });
    let manifest = folder.manifest();
    let assets = &manifest["assets"];
    assert!((0..COOK_COUNT).all(|index| assets.contains(&key(index))));
}

#[test]
fn cooking_a_model_again_drops_the_assets_it_no_longer_has_and_keeps_other_models() {
    let folder = ContentFolder::new();
    let cook = |key: &str, clip: &str| {
        let more = format!(
            r#""skins": [{{"joints": [0]}}],
               "animations": [{{"name": "{clip}",
                   "channels": [{{"sampler": 0, "target": {{"node": 0, "path": "translation"}}}}],
                   "samplers": [{{"input": 2, "output": 0}}]}}],"#
        );
        let triangle = Triangle {
            more: &more,
            ..Triangle::default()
        };
        let summary = folder.cook_model(&triangle.write(&folder, "."), key);
        assert_eq!(summary.model.animations.len(), 1);
        summary.model.animations[0].clone()
    };
    let other_clip = cook("engine://models/triangle/nested", "walk");
    let old_clip = cook(KEY, "walk");
    let new_clip = cook(KEY, "run");
    assert_ne!(old_clip, new_clip);
    let manifest = folder.manifest();
    let assets = &manifest["assets"];
    assert!(!assets.contains(&old_clip));
    assert!(assets.contains(&new_clip));
    assert!(assets.contains(&other_clip));
    assert!(assets.contains(KEY));
}

#[test]
fn the_material_and_texture_that_a_model_lost_leave_the_manifest() {
    let folder = ContentFolder::new();
    let cook = |primitives: &'static str, more: &str| {
        let triangle = Triangle {
            primitives,
            more,
            ..Triangle::default()
        };
        folder.cook_model(&triangle.write(&folder, "."), KEY);
        let manifest = folder.manifest();
        let keys = manifest["assets"].members().keys().cloned();
        keys.collect::<Vec<_>>()
    };
    let plain = cook(Triangle::default().primitives, "");
    let painted = cook(
        WITH_MATERIAL,
        r#""textures": [{"source": 0}],
            "images": [{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="}],
            "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],"#,
    );
    assert!(painted.len() > plain.len());
    assert_eq!(cook(Triangle::default().primitives, ""), plain);
}

/// What a cook that succeeds warns about.
fn warnings_of(triangle: &Triangle) -> (GltfCookSummary, Vec<String>) {
    let (cooked, messages) = logging::capture(|| triangle.cook(&ContentFolder::new()));
    let warnings = messages.into_iter();
    let warnings = warnings.filter(|(level, _)| *level == Level::Warn);
    (cooked.unwrap(), warnings.map(|(_, text)| text).collect())
}

#[test]
fn a_texture_placement_that_the_cook_does_not_apply_is_named() {
    let (_, warnings) = warnings_of(&Triangle {
        primitives: WITH_MATERIAL,
        more: r#""extensionsUsed": ["KHR_texture_transform"], "textures": [{"source": 0}],
            "images": [{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="}],
            "materials": [{"name": "Tiled", "emissiveTexture": {"index": 0, "texCoord": 1},
                           "pbrMetallicRoughness": {"baseColorTexture": {"index": 0,
                               "extensions": {"KHR_texture_transform": {"scale": [2, 2]}}}},
                           "normalTexture": {"index": 0}}],"#,
        ..Triangle::default()
    });
    let placements: Vec<&String> = warnings
        .iter()
        .filter(|text| text.contains("UV set"))
        .collect();
    assert_eq!(placements.len(), 2, "{warnings:?}");
    assert!(placements[0].contains("'Tiled': the base color"));
    assert!(placements[1].contains("'Tiled': the emissive"));
}

#[test]
fn an_animated_node_that_no_skin_holds_is_named() {
    let (summary, warnings) = warnings_of(&Triangle {
        more: r#""animations": [{"name": "open",
            "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
            "samplers": [{"input": 2, "output": 0}]}],"#,
        ..Triangle::default()
    });
    assert_eq!(summary.animations, 0);
    assert_eq!(warnings.len(), 1, "{warnings:?}");
    assert!(warnings[0].contains("anim_open' does not move 'Tri'"));
}

#[test]
fn a_texture_that_a_material_or_sidecar_names_must_cook() {
    let folder = ContentFolder::new();
    folder.write("paint.png", "not an image");
    let painted = Triangle {
        primitives: WITH_MATERIAL,
        more: r#""textures": [{"source": 0}], "images": [{"uri": "paint.png"}],
            "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],"#,
        ..Triangle::default()
    };
    let expected = "material 0 ('Paint'): albedo texture: image 'paint.png'";
    assert_fails_as(painted.cook(&folder), ErrorCode::InvalidData, expected);

    folder.write(
        "triangle.gltf.cook.json",
        r#"{"materials": [{"match": "Face", "face_sdf": "face_sfd.png"}]}"#,
    );
    let face = Triangle {
        primitives: WITH_MATERIAL,
        more: r#""materials": [{"name": "Face"}],"#,
        ..Triangle::default()
    };
    assert_fails(face.cook(&folder), "sidecar texture 'face_sfd.png'");
}

#[test]
fn a_bad_sidecar_or_mesh_is_named_and_primitives_that_draw_nothing_are_skipped() {
    let folder = ContentFolder::new();
    let mixed = Triangle {
        primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 1},
            {"attributes": {"POSITION": 0}, "indices": 1, "mode": 1},
            {"attributes": {"POSITION": 0}}]"#,
        more: r#""animations": [{"name": "Empty", "channels": [], "samplers": []}],"#,
        ..Triangle::default()
    };
    let summary = mixed.cook(&folder).unwrap();
    assert_eq!(
        [summary.meshes, summary.materials, summary.animations],
        [1, 1, 0]
    );

    folder.write("triangle.gltf.cook.json", "{}");
    let nothing_to_draw = Triangle {
        primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 0}]"#,
        ..Triangle::default()
    };
    assert_eq!(nothing_to_draw.cook(&folder).unwrap().meshes, 0);

    let sidecar = folder.write("triangle.gltf.cook.json", "{ not json");
    let cooked = Triangle::default().cook(&folder);
    assert_fails_as(cooked, ErrorCode::InvalidData, "Invalid cook sidecar");
    fs::remove_file(sidecar).unwrap();
}

#[test]
fn a_mesh_without_uvs_still_gets_unit_tangents_along_its_surface() {
    let folder = ContentFolder::new();
    Triangle::default().cook(&folder).unwrap();
    let mesh = folder.load::<Mesh>("engine://models/triangle/mesh_0");
    assert_eq!(mesh.vertices.len(), 3);
    for vertex in &mesh.vertices {
        assert!(vertex.normal.direction().dot(Vec3::NEG_Z) > 0.99999);
        let [x, y, z, side] = vertex.tangent.direction_and_side();
        assert!(Vec3::new(x, y, z).dot(Vec3::NEG_X) > 0.99999);
        assert_eq!(side, 1.0);
    }
}

#[test]
fn clips_that_share_a_name_each_keep_their_own_cooked_file() {
    const MOVE: &str = r#""channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
        "samplers": [{"input": 2, "output": 0}]"#;
    let clips = ["walk", "walk", "walk_1"].map(|name| format!(r#"{{"name": "{name}", {MOVE}}}"#));
    let more = format!(
        r#""skins": [{{"joints": [0]}}], "animations": [{}],"#,
        clips.join(", ")
    );
    let triangle = Triangle {
        more: &more,
        ..Triangle::default()
    };
    let summary = triangle.cook(&ContentFolder::new()).unwrap();
    assert_eq!(summary.animations, 3);
    let keys: BTreeSet<&String> = summary.model.animations.iter().collect();
    assert_eq!(keys.len(), 3);
}

#[test]
fn a_gltf_cooks_when_two_skins_bind_a_joint_in_different_poses() {
    for second_bind_height_m in [0.0, 0.5] {
        let mut glb = GlbWriter::default();
        for (name, height_m) in [("Body", 0.0), ("Outfit", second_bind_height_m)] {
            let mut inverse_bind = Mat4::IDENTITY.to_cols_array();
            inverse_bind[13] = height_m;
            let matrices = glb.add_floats("MAT4", 1, &inverse_bind);
            glb.append(
                "skins",
                json_object! {"name": name, "joints": vec![0], "inverseBindMatrices": matrices},
            );
        }
        glb.append("nodes", json_object! {"name": "Hips"});
        glb.append("scenes", json_object! {"nodes": vec![0]});
        glb.root.set("scene", 0);
        let folder = ContentFolder::new();
        folder.cook_model(&folder.write("skins.glb", glb.finish()), KEY);
    }
}

#[test]
fn empty_or_broken_data_is_refused() {
    use ErrorCode::InvalidData;
    let source = Uuid::NIL;
    let empty_mesh = cook_mesh_data(&RawMesh::default(), source);
    assert_fails_as(empty_mesh, InvalidData, "empty vertices");
    let mesh = |last_index, index_count| RawMesh {
        vertices: vec![RawVertex::default(); 3],
        indices: vec![0, 1, last_index],
        submeshes: vec![Submesh {
            index_count,
            ..Submesh::default()
        }],
        material_paths: vec!["engine://models/x/mat_0".to_owned()],
        ..RawMesh::default()
    };
    let out_of_range = cook_mesh_data(&mesh(7, 3), source);
    assert_fails_as(out_of_range, InvalidData, "out of vertex bounds");
    let too_short = cook_mesh_data(&mesh(2, 2), source);
    assert_fails_as(too_short, InvalidData, "No valid submeshes");
    let skeleton = cook_skeleton_data(&Skeleton::default(), source);
    assert_fails_as(skeleton, InvalidData, "Skeleton must have");
    let clip = cook_animation_data(&AnimationClip::default(), source);
    assert_fails_as(clip, InvalidData, "empty channels");
    cook_material_data(&Material::default(), source).unwrap();
}

#[test]
fn a_missing_or_unreadable_model_or_motion_is_named() {
    use ErrorCode::{InvalidData, NotFound};
    let folder = ContentFolder::new();
    let missing = folder.path("missing.gltf");
    let no_file = folder.try_cook_model(&missing, KEY);
    assert_fails_as(no_file, NotFound, "does not exist");
    let bad_key = folder.try_cook_model(&missing, "models/x");
    assert_fails_as(bad_key, InvalidData, "content root");
    let broken = folder.try_cook_model(&folder.write("broken.gltf", "{ not json"), KEY);
    assert_fails_as(broken, InvalidData, "The glTF cannot be read");

    let (motion, model) = (folder.path("dance.vmd"), folder.path("model.gltf"));
    let cook = |model_prefix: &str| {
        let options = VmdCookOptions {
            model_prefix: Some(model_prefix.to_owned()),
            ..VmdCookOptions::default()
        };
        cook_vmd_file(&motion, &model, &folder.cooked(), &options)
    };
    assert_fails_as(cook(KEY), NotFound, "cannot open motion");
    folder.write("dance.vmd", "Vocaloid Motion Data 0002");
    assert_fails_as(cook(KEY), NotFound, "cannot open model");
    assert_fails_as(cook("models/m"), InvalidData, "content root");
    folder.write("model.gltf", "{}");
    assert_fails_as(cook(KEY), InvalidData, "dance.vmd: not a VMD file");
}

#[test]
fn an_accessor_that_reaches_past_its_data_is_refused() {
    for (right, wrong, expected) in [
        (
            r#""bufferView": 0"#,
            r#""bufferView": 9"#,
            "buffer view 9 does not exist",
        ),
        (
            r#""buffer": 0"#,
            r#""buffer": 3"#,
            "buffer view 0 does not exist",
        ),
        (
            r#""byteLength": 36"#,
            r#""byteLength": 3600"#,
            "past the end of its buffer",
        ),
        (r#""byteLength": 36"#, r#""byteLength": 35"#, "accessor 0"),
        (r#""count": 3"#, r#""count": 4"#, "accessor 0"),
        (
            r#""count": 3"#,
            r#""count": 4611686018427387904"#,
            "accessor 0",
        ),
        (
            r#""bufferView": 0, "#,
            r#""bufferView": 0, "byteOffset": 100000, "#,
            "accessor 0",
        ),
        (
            r#""bufferView": 0, "#,
            r#""sparse": {"count": 9, "indices": {"bufferView": 1, "componentType": 5123},
                          "values": {"bufferView": 0}}, "#,
            "accessor 0",
        ),
    ] {
        let folder = ContentFolder::new();
        let model = Triangle::default().write(&folder, ".");
        let text = fs::read_to_string(&model).unwrap();
        assert!(text.contains(right));
        fs::write(&model, text.replacen(right, wrong, 1)).unwrap();
        let cooked = folder.try_cook_model(&model, KEY);
        assert_fails_as(cooked, ErrorCode::InvalidData, expected);
    }
}

#[test]
fn a_triangle_or_material_that_names_what_is_not_there_is_refused() {
    let folder = ContentFolder::new();
    let glowing = Triangle {
        primitives: WITH_MATERIAL,
        more: r#""materials": [{"emissiveFactor": [1, 1, 1]}],"#,
        ..Triangle::default()
    };
    for last_index in [7, 60000] {
        let cooked = Triangle {
            last_index,
            ..glowing
        }
        .cook(&folder);
        assert_fails_as(cooked, ErrorCode::InvalidData, "out of vertex bounds");
    }
    let unknown_material = Triangle {
        primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 1, "material": 7}]"#,
        ..glowing
    };
    let cooked = unknown_material.cook(&folder);
    assert_fails_as(cooked, ErrorCode::InvalidData, "material 7");
}
