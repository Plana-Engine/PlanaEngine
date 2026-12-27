use std::path::{Path, PathBuf};
use std::sync::Mutex;

use plana_core::math::{Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_render::scene::{
    BuiltinMesh, Decal, LocalLight, LocalLightShape, ObjectShape, Placement, RenderScene,
    SceneObject, SpotLight,
};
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

fn open_renderer() -> Option<Renderer> {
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
        Ok(gpu) => Some(Renderer::new(gpu).unwrap()),
        Err(error) => {
            println!("SKIP: {error}");
            None
        }
    }
}

fn object(id: u64, mesh: BuiltinMesh, position: WorldPosition) -> SceneObject {
    let checker = true;
    let placement = Placement {
        position,
        ..Placement::default()
    };
    SceneObject::new(id, ObjectShape::Builtin { mesh, checker }, placement)
}

/// A ball and a box in the sun, without any effect on the finished picture.
fn sunlit_shapes() -> RenderScene {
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
fn assert_looks_like(picture: &Picture, name: &str) {
    /// Graphics devices round differently, most of all where they filter a texture.
    const LARGEST_DIFFERENCE: u8 = 2;
    const DIFFERENT_SHARE: f64 = 0.005;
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

fn assert_draws(scene: &RenderScene, name: &str) {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for _ in 0..3 {
        renderer.draw(scene, (640, 360)).unwrap();
    }
    assert_looks_like(&renderer.read_picture().unwrap(), name);
    let complaints = COMPLAINTS.lock().unwrap();
    assert!(complaints.is_empty(), "{complaints:#?}");
}

#[test]
fn shapes_are_lit_by_the_sun_and_the_sky() {
    assert_draws(&sunlit_shapes(), "sunlit_shapes.png");
}

#[test]
fn near_things_hide_the_sky_and_the_sun() {
    let mut scene = sunlit_shapes();
    scene.post_process.ambient_occlusion.enabled = true;
    scene.environment.contact_shadow_length_m = 0.2;
    assert_draws(&scene, "occlusion_and_contact_shadows.png");
}

#[test]
fn local_lights_of_every_kind_light_the_shapes() {
    let mut scene = sunlit_shapes();
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.1;
    let light = |shape, (x, y, z)| LocalLight::new(shape, WorldPosition::new(x, y, z));
    let rect = LocalLightShape::Rect {
        half_size_m: Vec2::new(0.8, 0.4),
        two_sided: false,
    };
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.3,
        outer_cone_radians: 0.5,
        ..Default::default()
    });
    scene.local_lights = vec![
        LocalLight {
            direction: Vec3::new(0.2, -0.3, 1.0),
            color: Vec3::new(0.5, 1.0, 0.6),
            intensity: 4.0,
            cast_shadows: true,
            ..light(rect, (-0.6, 0.9, -1.8))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.3, 0.8),
            intensity: 0.5,
            range_m: 2.0,
            source_area_m2: 0.02,
            ..light(LocalLightShape::Point, (0.9, 0.3, 0.9))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.6, 0.3),
            intensity: 3.0,
            cast_shadows: true,
            ..light(LocalLightShape::Point, (-1.4, 1.2, 0.8))
        },
        LocalLight {
            direction: Vec3::new(-0.7, -0.65, -0.6),
            color: Vec3::new(0.4, 0.6, 1.0),
            intensity: 12.0,
            cast_shadows: true,
            ..light(spot, (2.6, 2.4, 1.4))
        },
    ];
    assert_draws(&scene, "local_lights.png");
}

#[test]
fn decals_paint_and_wet_the_ground_and_the_shapes() {
    let mut scene = sunlit_shapes();
    let paint = Decal {
        position: WorldPosition::new(-0.9, 0.0, 0.6),
        right: Vec3::new(0.8, 0.0, 0.6),
        up: Vec3::new(0.6, 0.0, -0.8),
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.7, 0.4, 0.2),
        color: Vec3::new(0.1, 0.4, 0.9),
        opacity: 0.8,
        roughness: 0.2,
        roughness_blend: 1.0,
        sort_order: 1,
        ..Default::default()
    };
    let under = Decal {
        position: WorldPosition::new(-0.4, 0.0, 0.8),
        color: Vec3::new(0.9, 0.7, 0.1),
        opacity: 1.0,
        sort_order: 0,
        ..paint.clone()
    };
    let wet = Decal {
        position: WorldPosition::new(1.2, 0.5, 0.4),
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.9, 0.9, 0.8),
        opacity: 0.0,
        wetness_ratio: 1.0,
        ..Default::default()
    };
    scene.decals = vec![paint, under, wet];
    assert_draws(&scene, "decals.png");
}
