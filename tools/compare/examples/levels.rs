//! Draws levels of the games as `cpp/levels.cpp` does with the C++ engine: `compare_levels.py` calls both.
//! `levels <folder with content/ and games/> <levels.json> <folder for the pictures>`

#[path = "../src/game_components.rs"]
mod game_components;

use std::env::args_os;
use std::error::Error;
use std::path::{Path, PathBuf};
use std::time::Instant;

use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use plana_core::json::Json;
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_platform::file_system::FileSystemConfig;
use plana_render::camera::Projection;
use plana_render::scene::RenderScene;
use plana_render::settings::ScreenReflectionQuality;
use plana_render::{Picture, Renderer};
use plana_render_extract::{FrameRequest, HistoryUse, RenderExtractor};
use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, find_shader_compiler};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_world::components::{GlobalTransform, Projection as CameraProjection};
use plana_world::draw_pose::DrawnCamera;
use plana_world::system::SystemStage;
use plana_world::world::World;
use plana_world::world_systems::ActiveCamera;
use third_person_sample::ThirdPersonSample;

type Outcome<T> = Result<T, Box<dyn Error>>;

/// The names of the components are known, so that the levels load; their systems are not ported.
struct Showcase;

impl Game for Showcase {
    fn name(&self) -> &'static str {
        "showcase"
    }
    fn register_types(&self, types: &mut GameTypes) {
        macro_rules! register {
            ($($component:ident)*) => { $(types.component::<game_components::$component>();)* };
        }
        register!(
            ViewCamera AgedUnit ToonStage LevelVariants SpellCaster SpellBolt LightPulse Grow Sway Expire SpawnAfter
            BreakAway CameraShot FilmLoop BagItem Bag ScheduledEvent ScheduleBoard Report Roster Hero HeroGear
            RosterCamera HeroFace HeroGreeting ScanTarget ScanView SettingsForm UiPage StoredItem Storage Workbench
            BenchLight BenchCamera WeatherPicker
        );
    }
    fn add_systems(&self, _: &mut GameSystems) {}
}

fn game_named(name: &str) -> Option<Box<dyn Game>> {
    Some(match name {
        "showcase" => Box::new(Showcase),
        "first_person_sample" => Box::new(FirstPersonSample),
        "horror_sample" => Box::new(HorrorSample),
        "third_person_sample" => Box::new(ThirdPersonSample),
        _ => return None,
    })
}

fn open_level(root: &Path, level: &Json) -> Outcome<Runtime> {
    let game = level.str_or("game", "");
    let files = FileSystemConfig {
        content_root: Some(root.join("content")),
        game_content_root: (!game.is_empty())
            .then(|| root.join("games").join(game).join("content")),
        save_folder: Some(std::env::temp_dir().join("compare_levels_saves")),
        ..FileSystemConfig::default()
    };
    let config = RuntimeConfig {
        files,
        scene: Some(level.str_or("scene", "").to_owned()),
        hot_reload: false,
        ..RuntimeConfig::default()
    };
    let mut runtime = Runtime::new(config, game_named(game))?;
    runtime.step_frames(level.get("ticks").as_u64().unwrap_or(0))?;
    Ok(runtime)
}

fn extract(runtime: &mut Runtime, world: &mut World) -> Outcome<RenderScene> {
    world.sync_transforms();
    world.update_active_camera();
    let camera = world.resource::<ActiveCamera>();
    if let Some(entity) = camera.and_then(|camera| camera.entity) {
        let camera = DrawnCamera {
            entity: Some(entity),
            pose: world.expect::<GlobalTransform>(entity).clone(),
            projection: world.expect::<CameraProjection>(entity).clone(),
            ..DrawnCamera::default()
        };
        world.set_resource(camera);
    }
    let extractor = |world: &mut World, request| {
        let extractor = world.service_mut::<RenderExtractor>();
        extractor.expect("the runtime has one").request(request);
    };
    let request = FrameRequest {
        history: HistoryUse::Record,
        wait_for_assets: true,
        ..FrameRequest::default()
    };
    extractor(world, request);
    runtime.systems().run_stage(SystemStage::Extract, world)?;
    let extractor = world.service_mut::<RenderExtractor>();
    let scene = extractor.and_then(RenderExtractor::take_scene);
    scene.ok_or_else(|| "no scene came out of the world".into())
}

fn vector(value: &Json) -> Option<[f64; 3]> {
    let number = |index| value.at(index).as_f64().expect("a number of a view");
    value.is_array().then(|| std::array::from_fn(number))
}

/// Looks at the level from another place than its own camera does.
fn place_camera(scene: &mut RenderScene, level: &Json, (width, height): (u32, u32)) {
    scene.camera.aspect_ratio = width as f32 / height as f32;
    if let (Some(from), Some(to)) = (vector(level.get("from")), vector(level.get("to"))) {
        let [x, y, z] = std::array::from_fn(|axis| (to[axis] - from[axis]) as f32);
        scene.camera.world_origin = WorldPosition::new(from[0], from[1], from[2]);
        scene.camera.forward = Vec3::new(x, y, z).normalize();
        scene.camera.up = Vec3::UP;
    }
    if let Some(degrees) = level.get("fov_y_deg").as_f32() {
        let fov_y_radians = degrees.to_radians();
        scene.camera.projection = Projection::Perspective { fov_y_radians };
    }
}

/// Leaves out effects, to find out which one makes a difference.
fn turn_off_effects(scene: &mut RenderScene, level: &Json) {
    let post = &mut scene.post_process;
    for effect in level.get("without").elements() {
        match effect.as_str().unwrap_or_default() {
            "reflections" => post.screen_reflections.quality = ScreenReflectionQuality::Off,
            "gi" => post.gi.enabled = false,
            "occlusion" => post.ambient_occlusion.enabled = false,
            "ray_traced_shadows" => post.ray_traced_shadows = false,
            "local_lights" => scene.local_lights.clear(),
            "decals" => scene.decals.clear(),
            "particles" => scene.particle_emitters.clear(),
            "volumetrics" => scene.volumetrics.enabled = false,
            "reflection_probes" => scene.reflection_probes.clear(),
            unknown => panic!("there is no effect '{unknown}'"),
        }
    }
}

fn save(path: &Path, picture: &Picture) -> Outcome<()> {
    let file = std::io::BufWriter::new(std::fs::File::create(path)?);
    let mut encoder = png::Encoder::new(file, picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    let mut writer = encoder.write_header()?;
    writer.write_image_data(&picture.rgba8)?;
    Ok(())
}

fn main() -> Outcome<()> {
    print_log();
    let arguments: Vec<_> = args_os().skip(1).map(PathBuf::from).collect();
    let [root, levels, out] = &arguments[..] else {
        return Err("a checkout, a file of levels and a folder for the pictures".into());
    };
    let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let shaders = ShaderCompiler {
        program: find_shader_compiler().ok_or("the Slang compiler is not here")?,
        shader_folder: repository.join("engine/render/shaders"),
        cache_folder: repository.join("target/tmp/shader_cache"),
    };
    let gpu = Gpu::open(GpuConfig {
        validation: true,
        shaders,
        pipeline_cache_file: None,
    })?;
    let mut renderer = Renderer::new(gpu)?;
    let levels = Json::parse(&std::fs::read(levels)?)?;
    for (name, level) in levels.members() {
        let started = Instant::now();
        let mut runtime = open_level(root, level)?;
        let mut world = std::mem::replace(&mut runtime.world, World::new(0));
        // The first one has nothing that moved since the frame before.
        extract(&mut runtime, &mut world)?;
        let mut scene = extract(&mut runtime, &mut world)?;
        let size = |key: &str| level.get(key).as_u32().expect("the size of a picture");
        let size = (size("width"), size("height"));
        place_camera(&mut scene, level, size);
        turn_off_effects(&mut scene, level);
        renderer.forget_last_frame();
        for _ in 0..level.get("frames").as_u32().expect("a number of frames") {
            renderer.draw(&scene, runtime.assets(), size)?;
        }
        save(&out.join(format!("{name}.png")), &renderer.read_picture()?)?;
        println!("{name}: {:.1} s", started.elapsed().as_secs_f32());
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
