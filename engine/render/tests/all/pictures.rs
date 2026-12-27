use std::ops::{Deref, DerefMut};
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex, MutexGuard, PoisonError};

use plana_asset::asset_manager::AssetManager;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};
use plana_platform::files::Files;
use plana_render::scene::{BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};
use plana_render::{Picture, Renderer};
use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, find_shader_compiler};

/// What anything logged as an error, and wrong use of Vulkan.
static COMPLAINTS: Mutex<Vec<String>> = Mutex::new(Vec::new());

struct ComplaintLogger;

impl log::Log for ComplaintLogger {
    fn enabled(&self, metadata: &log::Metadata) -> bool {
        metadata.level() <= log::Level::Warn
    }

    fn log(&self, record: &log::Record) {
        if self.enabled(record.metadata()) {
            let text = format!("{} {}: {}", record.level(), record.target(), record.args());
            println!("{text}");
            if record.level() != log::Level::Error && !text.contains("VALIDATION") {
                return;
            }
            COMPLAINTS.lock().unwrap().push(text);
        }
    }

    fn flush(&self) {}
}

struct NoFiles;

impl Files for NoFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        bail!("there is no '{path}'")
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("the renderer writes no files")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

/// Draws scenes that need no files.
pub struct TestRenderer {
    renderer: Renderer,
    assets: AssetManager,
}

impl TestRenderer {
    pub fn draw(&mut self, scene: &RenderScene, size: (u32, u32)) -> Result<()> {
        self.renderer.draw(scene, &self.assets, size)
    }
}

impl Deref for TestRenderer {
    type Target = Renderer;

    fn deref(&self) -> &Renderer {
        &self.renderer
    }
}

impl DerefMut for TestRenderer {
    fn deref_mut(&mut self) -> &mut Renderer {
        &mut self.renderer
    }
}

/// The renderer that all tests share in turn, as it takes seconds to open. It knows nothing of the pictures before.
pub fn open_renderer() -> Option<MutexGuard<'static, TestRenderer>> {
    static RENDERER: LazyLock<Option<Mutex<TestRenderer>>> =
        LazyLock::new(|| make_renderer().map(Mutex::new));
    let shared = RENDERER.as_ref()?;
    let mut renderer = shared.lock().unwrap_or_else(PoisonError::into_inner);
    renderer.forget_last_frame();
    Some(renderer)
}

fn make_renderer() -> Option<TestRenderer> {
    static LOGGER: ComplaintLogger = ComplaintLogger;
    if log::set_logger(&LOGGER).is_ok() {
        log::set_max_level(log::LevelFilter::Warn);
    }
    let Some(program) = find_shader_compiler() else {
        println!("SKIP: the Slang compiler is not here");
        return None;
    };
    let config = GpuConfig {
        validation: true,
        shaders: ShaderCompiler {
            program,
            shader_folder: Path::new(env!("CARGO_MANIFEST_DIR")).join("shaders"),
            cache_folder: Path::new(env!("CARGO_TARGET_TMPDIR")).join("shader_cache"),
        },
    };
    match Gpu::open(config) {
        Ok(gpu) => Some(TestRenderer {
            renderer: Renderer::new(gpu).unwrap(),
            assets: AssetManager::new(Arc::new(NoFiles)),
        }),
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
    cube.placement.rotation = Quat::angle_axis(0.6, Vec3::UP);
    scene.objects = vec![ground, ball, cube];
    scene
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
    /// Graphics devices round differently.
    const LARGEST_DIFFERENCE: u8 = 2;
    const DIFFERENT_SHARE: f64 = 0.002;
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

pub fn assert_no_complaints() {
    let complaints = COMPLAINTS.lock().unwrap();
    assert!(complaints.is_empty(), "{complaints:#?}");
}

#[test]
fn shapes_are_lit_by_the_sun_and_the_sky() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let scene = sunlit_shapes();
    for _ in 0..3 {
        renderer.draw(&scene, (640, 360)).unwrap();
    }
    let picture = renderer.read_picture().unwrap();
    assert_looks_like(&picture, "sunlit_shapes.png");
    assert_no_complaints();
}
