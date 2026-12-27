use std::ops::Range;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, LazyLock, Mutex, MutexGuard, OnceLock, PoisonError};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{MaterialRecord, PixelFormat, TextureHeader};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::texture::{Mip, Texture};
use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_platform::file_system::{Access, FileSystem};
use plana_render::scene::{BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};
use plana_render::{Picture, Renderer};
use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, ShaderSource, find_shader_compiler};

/// Everything that the tests of this process logged from warnings on.
static LOGGED: Mutex<Vec<String>> = Mutex::new(Vec::new());

struct ComplaintLogger;

impl log::Log for ComplaintLogger {
    fn enabled(&self, metadata: &log::Metadata) -> bool {
        metadata.level() <= log::Level::Warn
    }

    fn log(&self, record: &log::Record) {
        if self.enabled(record.metadata()) {
            let text = format!("{} {}: {}", record.level(), record.target(), record.args());
            println!("{text}");
            LOGGED.lock().unwrap().push(text);
        }
    }

    fn flush(&self) {}
}

/// The cooked assets of the engine that the tests draw.
fn cooked_engine_content() -> &'static Path {
    const DRAWN: [&str; 3] = [
        "materials/water/foam_pattern.png",
        "materials/water/sea.material.json",
        "skies/cloud_towers.png",
    ];
    static FOLDER: OnceLock<PathBuf> = OnceLock::new();
    FOLDER.get_or_init(|| {
        let folder = Path::new(env!("CARGO_TARGET_TMPDIR")).join("engine_content");
        for asset in DRAWN {
            let options = [
                ("--input", content().join(asset).display().to_string()),
                ("--output", folder.join("cooked").display().to_string()),
                ("--prefix", format!("engine://{asset}")),
            ];
            let arguments: Vec<_> = options
                .into_iter()
                .flat_map(|(name, value)| [name.to_owned(), value])
                .collect();
            assert_eq!(plana_cooker::app::run(&arguments), 0, "{asset}");
        }
        folder
    })
}

fn content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content")
}

pub fn engine_files() -> FileSystem {
    let mut files = FileSystem::default();
    files.mount_folder("engine", &content(), 0, Access::ReadOnly);
    files.mount_folder("engine", cooked_engine_content(), 1, Access::ReadOnly);
    files
}

/// Of the engine itself, no game.
pub fn engine_assets() -> AssetManager {
    let assets = AssetManager::new(Arc::new(engine_files()));
    assets
        .load_manifest("engine://cooked/asset_manifest.json")
        .unwrap();
    assets
}

pub fn engine_and_game_assets(game: &Path) -> AssetManager {
    let mut files = engine_files();
    files.mount_folder("game", game, 0, Access::ReadOnly);
    AssetManager::new(Arc::new(files))
}

/// The renderer that all tests share in turn, as it takes seconds to open. It knows nothing of the pictures before.
pub fn open_renderer() -> Option<MutexGuard<'static, Renderer>> {
    static RENDERER: LazyLock<Option<Mutex<Renderer>>> =
        LazyLock::new(|| make_renderer().map(Mutex::new));
    let shared = RENDERER.as_ref()?;
    let mut renderer = shared.lock().unwrap_or_else(PoisonError::into_inner);
    renderer.forget_last_frame();
    renderer.forget_light_probes();
    // Tests give the same names to different materials.
    renderer.mark_assets_unused();
    renderer.free_unused_assets(&[]);
    Some(renderer)
}

/// `None` on a machine without one.
pub fn shader_compiler() -> Option<ShaderCompiler> {
    let Some(program) = find_shader_compiler() else {
        println!("SKIP: the Slang compiler is not here");
        return None;
    };
    Some(ShaderCompiler {
        program,
        shader_folder: Path::new(env!("CARGO_MANIFEST_DIR")).join("shaders"),
        cache_folder: Path::new(env!("CARGO_TARGET_TMPDIR")).join("shader_cache"),
    })
}

fn make_renderer() -> Option<Renderer> {
    make_renderer_with(shader_compiler()?.into())
}

pub fn make_renderer_with(shaders: ShaderSource) -> Option<Renderer> {
    static LOGGER: ComplaintLogger = ComplaintLogger;
    if log::set_logger(&LOGGER).is_ok() {
        log::set_max_level(log::LevelFilter::Warn);
    }
    let config = GpuConfig {
        validation: true,
        shaders,
        pipeline_cache_file: None,
    };
    match Gpu::open(config) {
        Ok(gpu) => {
            let mut renderer = Renderer::new(gpu).unwrap();
            let files = engine_assets();
            renderer.finish_passes(files.files().as_ref()).unwrap();
            Some(renderer)
        }
        Err(error) => {
            println!("SKIP: {error}");
            None
        }
    }
}

pub fn object(id: u64, mesh: BuiltinMesh, position: WorldPosition) -> SceneObject {
    let checker = true;
    let placement = Placement {
        position,
        ..Placement::default()
    };
    SceneObject::new(id, ObjectShape::Builtin { mesh, checker }, placement)
}

/// A ball and a box in the sun, without any effect on the finished picture.
pub fn sunlit_shapes() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.6, 3.6);
    scene.camera.forward = Vec3::new(0.0, -0.3, -1.0).normalize();
    scene.environment.contact_shadow_length_m = 0.0;
    scene.environment.sun_intensity = 3.2;

    let post = &mut scene.post_process;
    post.anti_aliasing = AntiAliasingMode::None;
    post.ambient_occlusion.enabled = false;
    post.bloom.enabled = false;
    post.depth_of_field.enabled = false;
    post.motion_blur.enabled = false;
    post.auto_exposure_enabled = false;
    post.screen_reflections.quality = ScreenReflectionQuality::Off;
    post.ray_traced_shadows = false;
    post.gi.enabled = false;
    post.occlusion_culling_enabled = false;

    let mut ground = object(1, BuiltinMesh::Plane, WorldPosition::default());
    ground.placement.scale = Vec3::new(10.0, 1.0, 10.0);
    let mut ball = object(2, BuiltinMesh::Sphere, WorldPosition::new(0.0, 0.5, 0.0));
    ball.shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Sphere,
        checker: false,
    };
    ball.tint_color = Vec4::new(0.8, 0.25, 0.2, 1.0);
    let mut cube = object(3, BuiltinMesh::Box, WorldPosition::new(1.3, 0.5, -0.4));
    cube.placement.rotation = Quat::from_axis_angle(Vec3::Y, 0.6);
    scene.objects = vec![ground, ball, cube];
    scene
}

/// A material in memory. Each has a key of its own, as the renderer that all tests share keeps those it has seen.
pub struct MadeMaterial {
    key: String,
    _in_use: Lease<Material>,
}

impl MadeMaterial {
    pub fn new(assets: &AssetManager, record: MaterialRecord) -> Self {
        Self::with_code(assets, record, None)
    }

    /// Drawn by the surface code at a content path.
    pub fn with_code(
        assets: &AssetManager,
        record: MaterialRecord,
        custom_shader: Option<String>,
    ) -> Self {
        static COUNT: AtomicU32 = AtomicU32::new(0);
        let number = COUNT.fetch_add(1, Ordering::Relaxed);
        let key = format!("engine://made_material_{number}");
        let material = Material {
            record,
            custom_shader,
            ..Material::default()
        };
        Self {
            _in_use: assets.add_made(&key, material),
            key,
        }
    }

    pub fn object(&self, mesh: BuiltinMesh, placement: Placement) -> SceneObject {
        object_of(&self.key, mesh, placement)
    }

    pub fn solid_box(&self, center: WorldPosition, size: Vec3) -> SceneObject {
        solid_box(center, size, &self.key)
    }
}

pub fn object_of(material: &str, mesh: BuiltinMesh, placement: Placement) -> SceneObject {
    let shape = ObjectShape::Builtin {
        mesh,
        checker: false,
    };
    SceneObject {
        material: Some(StringId::new(material)),
        wait_for_assets: true,
        ..SceneObject::new(0, shape, placement)
    }
}

/// A box of a material that the test made.
pub fn solid_box(center: WorldPosition, size: Vec3, material: &str) -> SceneObject {
    let placement = Placement {
        position: center,
        scale: size,
        ..Placement::default()
    };
    object_of(material, BuiltinMesh::Box, placement)
}

/// For tests that draw the same few materials in many scenes: only one test at a time may use the key.
pub fn add_material(assets: &AssetManager, key: &str, record: MaterialRecord) -> Lease<Material> {
    let material = Material {
        record,
        ..Material::default()
    };
    assets.add_made(key, material)
}

/// A texture of 8 bits for each of 4 channels, by the bytes of its mips from the largest on.
pub fn made_texture(width: u32, height: u32, mips: Vec<Vec<u8>>) -> Texture {
    let header = TextureHeader {
        width,
        height,
        array_layers: 1,
        mip_levels: mips.len() as u32,
        pixel_format: PixelFormat::Rgba8Unorm,
        is_cubemap: 0,
        is_normal_map: 0,
        is_srgb: 0,
        reserved: [0; 3],
    };
    let mips = (0..).zip(mips).map(|(level, pixels)| Mip {
        level,
        layer: 0,
        width: (width >> level).max(1),
        height: (height >> level).max(1),
        pixels,
    });
    Texture {
        header,
        mips: mips.collect(),
        logical_path: String::new(),
        content_hash: Uuid::default(),
    }
}

pub fn mean_difference(a: &Picture, b: &Picture) -> f64 {
    let bytes = a.rgba8.iter().zip(&b.rgba8);
    let sum: f64 = bytes.map(|(a, b)| f64::from(a.abs_diff(*b))).sum();
    sum / (255.0 * a.rgba8.len() as f64)
}

pub fn pixel(picture: &Picture, x: u32, y: u32) -> [u8; 4] {
    let at = ((y * picture.width + x) * 4) as usize;
    picture.rgba8[at..at + 4].try_into().unwrap()
}

/// The mean brightness of a part of the picture, from 0 to 1 as it is stored.
pub fn mean_luma(picture: &Picture, columns: Range<u32>, rows: Range<u32>) -> f64 {
    let count = f64::from((columns.end - columns.start) * (rows.end - rows.start));
    let lumas = rows.flat_map(|y| {
        columns.clone().map(move |x| {
            let start = ((y * picture.width + x) * 4) as usize;
            let [red, green, blue] = [0, 1, 2].map(|i| f64::from(picture.rgba8[start + i]));
            (0.2126 * red + 0.7152 * green + 0.0722 * blue) / 255.0
        })
    });
    lumas.sum::<f64>() / count
}

/// Of any color of any pixel, from 0 to 255.
pub fn largest_difference(a: &Picture, b: &Picture) -> u8 {
    assert_eq!(a.rgba8.len(), b.rgba8.len());
    let colors = a.rgba8.iter().zip(&b.rgba8);
    colors.map(|(a, b)| a.abs_diff(*b)).max().unwrap_or(0)
}

fn save(path: &Path, picture: &Picture) {
    let file = std::io::BufWriter::new(std::fs::File::create(path).unwrap());
    let mut encoder = png::Encoder::new(file, picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    let mut writer = encoder.write_header().unwrap();
    writer.write_image_data(&picture.rgba8).unwrap();
}

fn open_reference(name: &str) -> Picture {
    let path = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/pictures")
        .join(name);
    let file = std::io::BufReader::new(std::fs::File::open(path).unwrap());
    let mut decoder = png::Decoder::new(file);
    decoder.set_transformations(png::Transformations::ALPHA);
    let mut reader = decoder.read_info().unwrap();
    let mut rgba8 = vec![0; reader.output_buffer_size().unwrap()];
    let info = reader.next_frame(&mut rgba8).unwrap();
    assert_eq!(info.color_type, png::ColorType::Rgba);
    Picture {
        width: info.width,
        height: info.height,
        rgba8,
    }
}

/// The drawn picture is left beside the build for a look at it.
pub fn assert_looks_like(picture: &Picture, name: &str) {
    /// Graphics devices round differently, most of all where they filter a texture. The pictures were drawn on Linux.
    const LARGEST_DIFFERENCE: u8 = if cfg!(windows) { 3 } else { 2 };
    const DIFFERENT_SHARE: f64 = if cfg!(windows) { 0.01 } else { 0.005 };
    let path = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    save(&path, picture);
    let reference = open_reference(name);
    assert_eq!(
        (picture.width, picture.height),
        (reference.width, reference.height)
    );
    let is_different = |(a, b): &(&[u8], &[u8])| {
        a.iter()
            .zip(*b)
            .any(|(a, b)| a.abs_diff(*b) > LARGEST_DIFFERENCE)
    };
    let pixels = picture.rgba8.chunks(4).zip(reference.rgba8.chunks(4));
    let count = pixels.filter(is_different).count();
    let share = count as f64 / f64::from(picture.width * picture.height);
    assert!(
        share <= DIFFERENT_SHARE,
        "{count} pixels differ: {}",
        path.display()
    );
}

fn logged(is_wanted: impl Fn(&str) -> bool) -> Vec<String> {
    let logged = LOGGED.lock().unwrap();
    let wanted = logged.iter().filter(|text| is_wanted(text));
    wanted.cloned().collect()
}

pub fn logged_with(words: &str) -> Vec<String> {
    logged(|text| text.contains(words))
}

/// Nothing logged an error, and Vulkan was used right.
pub fn assert_no_complaints() {
    let complaints = logged(|text| text.starts_with("ERROR") || text.contains("VALIDATION"));
    assert!(complaints.is_empty(), "{complaints:#?}");
}

pub fn assert_draws(scene: &RenderScene, name: &str) {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    for _ in 0..3 {
        renderer.draw(scene, &assets, (640, 360)).unwrap();
    }
    assert_looks_like(&renderer.read_picture().unwrap(), name);
    assert_no_complaints();
}

#[test]
fn shapes_are_lit_by_the_sun_and_the_sky() {
    assert_draws(&sunlit_shapes(), "sunlit_shapes.png");
}
