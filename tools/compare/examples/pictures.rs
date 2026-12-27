//! Draws the scenes that `compare_pictures.py` describes, as `cpp/pictures.cpp` does with the C++ renderer:
//! `pictures <content folder> <scenes.json> <folder for the pictures>`.

use std::env::args_os;
use std::error::Error;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::json::Json;
use plana_core::math::{Mat4, Quat, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_platform::file_system::{FileSystem, FileSystemConfig};
use plana_render::scene::{
    BonePaletteList, BonePaletteSlice, BuiltinMesh, FaceFrame, LocalLight, LocalLightShape,
    MorphWeight, ObjectShape, Placement, Poses, RenderScene, SceneObject, ShadingOverride,
    SkinnedBones, SpotLight,
};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality, ToonSettings};
use plana_render::{Picture, Renderer};
use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, find_shader_compiler};

fn numbers<const COUNT: usize>(value: &Json) -> Option<[f64; COUNT]> {
    value.is_array().then(|| {
        std::array::from_fn(|index| value.at(index).as_f64().expect("a number in the scene"))
    })
}

fn vector(value: &Json) -> Option<Vec3> {
    numbers(value).map(|[x, y, z]| Vec3::new(x as f32, y as f32, z as f32))
}

fn vector4(value: &Json) -> Option<Vec4> {
    numbers(value).map(|[x, y, z, w]| Vec4::new(x as f32, y as f32, z as f32, w as f32))
}

fn position(value: &Json) -> WorldPosition {
    let [x, y, z] = numbers(value).expect("a position");
    WorldPosition::new(x, y, z)
}

fn rotation(value: &Json) -> Quat {
    vector4(value).map_or(Quat::IDENTITY, |turn| {
        Quat::angle_axis(turn.w, turn.xyz().normalize())
    })
}

fn turn_off_effects(scene: &mut RenderScene, effects: &Json) {
    let has = |name: &str| {
        let mut effects = effects.elements().iter();
        effects.any(|effect| effect.as_str() == Some(name))
    };
    let post = &mut scene.post_process;
    post.anti_aliasing = AntiAliasingMode::None;
    post.auto_exposure_enabled = false;
    if !has("contact_shadows") {
        scene.environment.contact_shadow_length_m = 0.0;
    }
    if has("screen_reflections") {
        // They come from the averaged picture.
        post.anti_aliasing = AntiAliasingMode::Taa;
    } else {
        post.screen_reflections.quality = ScreenReflectionQuality::Off;
    }
    post.ambient_occlusion.enabled = has("ambient_occlusion");
    post.bloom.enabled = has("bloom");
    post.depth_of_field.enabled = has("depth_of_field");
    post.motion_blur.enabled = has("motion_blur");
    post.ray_traced_shadows = has("ray_traced_shadows");
    post.gi.enabled = has("gi");
    post.occlusion_culling_enabled = has("occlusion_culling");
    let toon = &mut scene.toon.shading;
    if !has("eyes_through_hair") {
        toon.eyes_through_hair.enabled = false;
    }
    if !has("bangs_shadow") {
        toon.bangs_shadow.enabled = false;
    }
    if !has("outline") {
        toon.outline.enabled = false;
    }
    if has("rich_toon_look") {
        toon_look(&mut scene.toon);
    }
}

/// What the default look leaves off.
fn toon_look(toon: &mut ToonSettings) {
    let look = &mut toon.shading;
    look.eyes.layers_blend = 1.0;
    look.hair_shine.strand_split = 0.6;
    look.hair_shine.fine_strand_strength = 0.5;
    look.hair_shine.shade_spherical_blend = 0.4;
    look.shine.fabric_roughness_look_blend = 0.7;
    look.shine.fabric_fiber_ratio = 0.3;
    look.light.shade_sky_color_blend = 0.5;
    look.light.skin_warming_ratio = 0.5;
    for row in &mut toon.ramp_rows {
        row.first_shade_tint = Vec3::new(0.7, 0.5, 0.6);
        row.first_shade_amount_ratio = 0.45;
        row.second_shade_amount_ratio = 0.3;
    }
}

fn spot(from: &Json) -> LocalLight {
    let shape = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.4,
        outer_cone_radians: 0.5,
        toon_key_light: from.get("toon_key").as_bool().unwrap_or(false),
        ..Default::default()
    });
    let direction = vector(from.get("direction")).unwrap_or(Vec3::FORWARD);
    LocalLight {
        direction: direction.normalize(),
        color: Vec3::new(1.0, 0.8, 0.6),
        intensity: from.get("intensity").as_f32().unwrap_or(1.0),
        cast_shadows: true,
        ..LocalLight::new(shape, position(from.get("position")))
    }
}

fn face(from: &Json) -> FaceFrame {
    FaceFrame {
        center: position(from.get("center")),
        forward: vector(from.get("forward")).unwrap_or(Vec3::FORWARD),
        right: vector(from.get("right")).unwrap_or(Vec3::RIGHT),
        radius_m: from.get("radius").as_f32().unwrap_or(0.13),
        eye_look: plana_render::scene::EyeLook::default(),
    }
}

fn add_object(scene: &mut RenderScene, from: &Json, bone_count: u32) {
    let mesh = from.get("mesh").as_str().expect("a mesh");
    let checker = from.get("checker").as_bool().unwrap_or(false);
    let shape = match BuiltinMesh::from_path(mesh) {
        Some(mesh) => ObjectShape::Builtin { mesh, checker },
        None => ObjectShape::Cooked(StringId::new(mesh)),
    };
    let placement = Placement {
        position: position(from.get("position")),
        rotation: rotation(from.get("rotation")),
        scale: vector(from.get("scale")).unwrap_or(Vec3::splat(1.0)),
    };
    let id = scene.objects.len() as u64 + 1;
    let first_morph = scene.morph_channels.len() as u32;
    let morphs = from.get("morphs").elements().iter().map(|morph| {
        let weight = morph.get("weight").as_f32().unwrap_or(1.0);
        MorphWeight {
            target_name: String::new(),
            target_index: morph.get("index").as_u32(),
            weight,
            previous_weight: weight,
        }
    });
    scene.morph_channels.extend(morphs);
    let is_skinned = from.get("skinned").as_bool().unwrap_or(false);
    let object = SceneObject {
        material: from.get("material").as_str().map(StringId::new),
        wait_for_assets: true,
        tint_color: vector4(from.get("tint")).unwrap_or(Vec4::splat(1.0)),
        shader_params: vector4(from.get("shader_params")).unwrap_or(Vec4::ZERO),
        forced_lod: from.get("lod").as_u32(),
        character_id: from.get("character").as_u64(),
        bones: is_skinned.then_some(SkinnedBones {
            offset: 0,
            count: bone_count,
            previous_offset: Some(0),
        }),
        morph_channels: first_morph..scene.morph_channels.len() as u32,
        shading: match from.get("shading").as_str() {
            None => ShadingOverride::FromMaterial,
            Some("toon") => ShadingOverride::Toon,
            Some("unlit") => ShadingOverride::Unlit,
            Some(_) => ShadingOverride::LitPbr,
        },
        face: from.find("face").map(face),
        ..SceneObject::new(id, shape, placement)
    };
    scene.objects.push(object);
}

fn make_scene(from: &Json) -> RenderScene {
    let mut scene = RenderScene::default();
    let camera = from.get("camera");
    scene.camera.world_origin = position(camera.get("position"));
    if let Some(forward) = vector(camera.get("forward")) {
        scene.camera.forward = forward.normalize();
    }
    scene.environment.sun_intensity = from.get("sun_intensity").as_f32().unwrap_or(3.2);
    if let Some(to_sun) = vector(from.get("to_sun")) {
        scene.direction_to_sun = to_sun.normalize();
    }
    turn_off_effects(&mut scene, from.get("effects"));
    scene.local_lights = from.get("spots").elements().iter().map(spot).collect();

    let bones = from.get("bones").elements().iter();
    let matrices: Vec<Mat4> = bones
        .map(|bone| {
            let places: [f64; 16] = numbers(bone).expect("a matrix");
            Mat4(std::array::from_fn(|column| {
                let [x, y, z, w] = std::array::from_fn(|row| places[column * 4 + row] as f32);
                Vec4::new(x, y, z, w)
            }))
        })
        .collect();
    let bone_count = matrices.len() as u32;
    if bone_count > 0 {
        let slice = BonePaletteSlice {
            pose_key: 1,
            offset: 0,
            count: bone_count,
        };
        let slices = vec![slice];
        let list = Arc::new(BonePaletteList { slices, matrices });
        let poses = Poses {
            from: Arc::clone(&list),
            to: list,
            alpha: 1.0,
        };
        scene.poses = Some(poses.clone());
        scene.previous_poses = Some(poses);
    }
    for object in from.get("objects").elements() {
        add_object(&mut scene, object, bone_count);
    }
    scene
}

fn save(path: &Path, picture: &Picture) -> Result<(), Box<dyn Error>> {
    let file = std::io::BufWriter::new(std::fs::File::create(path)?);
    let mut encoder = png::Encoder::new(file, picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    let mut writer = encoder.write_header()?;
    writer.write_image_data(&picture.rgba8)?;
    Ok(())
}

fn main() -> Result<(), Box<dyn Error>> {
    print_log();
    let [content, scenes, out] = args_os()
        .skip(1)
        .map(PathBuf::from)
        .collect::<Vec<_>>()
        .try_into()
        .expect("a content folder, a file of scenes and a folder for the pictures");
    let scenes = Json::parse(&std::fs::read(&scenes)?)?;
    let files = FileSystem::open(&FileSystemConfig {
        content_root: Some(content),
        ..FileSystemConfig::default()
    });
    let assets = AssetManager::new(Arc::new(files));
    assets.load_manifest("engine://cooked/asset_manifest.json")?;
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let shaders = ShaderCompiler {
        program: find_shader_compiler().ok_or("the Slang compiler is not here")?,
        shader_folder: root.join("engine/render/shaders"),
        cache_folder: root.join("target/tmp/shader_cache"),
    };
    let gpu = Gpu::open(GpuConfig {
        validation: true,
        shaders,
    })?;
    let mut renderer = Renderer::new(gpu)?;
    for (name, from) in scenes.members() {
        let size = |key: &str| from.get(key).as_u32().expect("the size of a picture");
        let scene = make_scene(from);
        renderer.forget_last_frame();
        for _ in 0..from.get("frames").as_u32().unwrap_or(3) {
            renderer.draw(&scene, &assets, (size("width"), size("height")))?;
        }
        save(&out.join(format!("{name}.png")), &renderer.read_picture()?)?;
        println!("{name}");
    }
    Ok(())
}

fn print_log() {
    struct Printer;
    impl log::Log for Printer {
        fn enabled(&self, _: &log::Metadata) -> bool {
            true
        }
        fn log(&self, record: &log::Record) {
            eprintln!("{} {}: {}", record.level(), record.target(), record.args());
        }
        fn flush(&self) {}
    }
    log::set_logger(&Printer).expect("the first logger");
    log::set_max_level(log::LevelFilter::Warn);
}
