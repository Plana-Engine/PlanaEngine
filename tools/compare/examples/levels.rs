//! Draws levels of the games as `cpp/levels.cpp` does with the C++ engine: `compare_levels.py` calls both.
//! `levels <folder with content/ and games/> <levels.json> <folder for the pictures>`

use std::collections::BTreeMap;
use std::env::args_os;
use std::error::Error;
use std::path::{Path, PathBuf};
use std::time::Instant;

use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_gameplay::game::Game;
use plana_pictures::file::save_png;
use plana_platform::file_system::FileSystemConfig;
use plana_platform::input::InputFrame;
use plana_render::Renderer;
use plana_render::camera::Projection;
use plana_render::scene::RenderScene;
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};
use plana_render_extract::{FrameRequest, HistoryUse, RenderExtractor};
use plana_rhi::{Gpu, GpuConfig, GpuTimes, RayTracing, ShaderCompiler, find_shader_compiler};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_world::components::{GlobalTransform, Projection as CameraProjection};
use plana_world::draw_pose::DrawnCamera;
use plana_world::system::SystemStage;
use plana_world::world::World;
use plana_world::world_systems::ActiveCamera;
use showcase::Showcase;
use template_3d::Template3d;
use third_person_sample::ThirdPersonSample;

type Outcome<T> = Result<T, Box<dyn Error>>;

fn game_named(name: &str) -> Option<Box<dyn Game>> {
    Some(match name {
        "showcase" => Box::new(Showcase),
        "first_person_sample" => Box::new(FirstPersonSample),
        "horror_sample" => Box::new(HorrorSample),
        "third_person_sample" => Box::new(ThirdPersonSample),
        "template_3d" => Box::new(Template3d),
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
    Ok(Runtime::new(config, game_named(game))?)
}

fn extract(runtime: &mut Runtime) -> Outcome<RenderScene> {
    let mut world = std::mem::replace(&mut runtime.world, World::new(0));
    let scene = extract_from(runtime, &mut world);
    runtime.world = world;
    scene
}

fn extract_from(runtime: &mut Runtime, world: &mut World) -> Outcome<RenderScene> {
    world.sync_transforms();
    world.update_active_camera();
    let camera = world.resource::<ActiveCamera>();
    if let Some(entity) = camera.and_then(|camera| camera.entity) {
        // The counts of cuts go on.
        let last = world.resource::<DrawnCamera>().cloned();
        let camera = DrawnCamera {
            entity: Some(entity),
            pose: world.expect::<GlobalTransform>(entity).clone(),
            projection: world.expect::<CameraProjection>(entity).clone(),
            ..last.unwrap_or_default()
        };
        world.set_resource(camera);
    }
    let request = FrameRequest {
        history: HistoryUse::Record,
        wait_for_assets: true,
        ..FrameRequest::default()
    };
    let extractor = world.service_mut::<RenderExtractor>();
    extractor.expect("the runtime has one").request(request);
    runtime.systems().run_stage(SystemStage::Extract, world)?;
    let extractor = world.service_mut::<RenderExtractor>();
    let scene = extractor.and_then(RenderExtractor::take_scene);
    scene.ok_or_else(|| "no scene came out of the world".into())
}

fn vector(value: &Json) -> Option<[f64; 3]> {
    let number = |index: usize| value[index].as_f64().expect("a number of a view");
    value.is_array().then(|| std::array::from_fn(number))
}

/// Where a camera that moves through `path` is: it goes straight from one place to the next, unless that one is a cut.
fn place_on_path(path: &Json, tick: u32) -> ([f64; 3], [f64; 3], u64) {
    let tick_of = |place: &Json| place["tick"].as_u32().expect("the tick of a place");
    let places = path.elements();
    let passed = places.iter().filter(|place| tick_of(place) <= tick);
    let last = passed.clone().count() - 1;
    let cuts = passed.filter(|place| place["cut"].as_bool() == Some(true));
    let (from, to) = (&places[last]["from"], &places[last]["to"]);
    let mut view = [from, to].map(|place| vector(place).expect("a place of a camera"));
    if let Some(next) = places.get(last + 1).filter(|next| next["cut"].is_null()) {
        let start = tick_of(&places[last]);
        let share = f64::from(tick - start) / f64::from(tick_of(next) - start);
        for (place, key) in view.iter_mut().zip(["from", "to"]) {
            let target = vector(&next[key]).expect("a place of a camera");
            for (value, target) in place.iter_mut().zip(target) {
                *value += (target - *value) * share;
            }
        }
    }
    (view[0], view[1], cuts.count() as u64)
}

/// Looks at the level from another place than its own camera does.
fn place_camera(scene: &mut RenderScene, level: &Json, (width, height): (u32, u32), tick: u32) {
    scene.camera.aspect_ratio = width as f32 / height as f32;
    let still = vector(&level["from"]).zip(vector(&level["to"]));
    let moving = level["path"].is_array().then(|| {
        let (from, to, cuts) = place_on_path(&level["path"], tick);
        scene.camera_cut_key += cuts << 32;
        (from, to)
    });
    if let Some((from, to)) = moving.or(still) {
        let [x, y, z] = std::array::from_fn(|axis| (to[axis] - from[axis]) as f32);
        scene.camera.world_origin = WorldPosition::new(from[0], from[1], from[2]);
        scene.camera.forward = Vec3::new(x, y, z).normalize();
        scene.camera.up = Vec3::Y;
    }
    if let Some(degrees) = level["fov_y_deg"].as_f32() {
        let fov_y_radians = degrees.to_radians();
        scene.camera.projection = Projection::Perspective { fov_y_radians };
    }
}

/// What the player does in this tick.
fn play(runtime: &mut Runtime, level: &Json, tick: u32) {
    let of = |act: &Json, key: &str| act[key].as_u32().expect("a tick of the play");
    let acts = level["play"].elements();
    let Some(act) = acts
        .iter()
        .rfind(|act| (of(act, "first")..of(act, "end")).contains(&tick))
    else {
        return;
    };
    let pair = |key: &str| {
        let value = |index: usize| act[key][index].as_f32().unwrap_or(0.0);
        Vec2::new(value(0), value(1))
    };
    runtime.platform().inject_input(InputFrame {
        injected_move: pair("move"),
        look_delta: pair("look"),
        injected: true,
        ..InputFrame::default()
    });
}

/// What each pass took on the graphics card, in all frames that were drawn.
#[derive(Default)]
struct PassTimes(BTreeMap<&'static str, Vec<f64>>);

impl PassTimes {
    fn add(&mut self, frame: &GpuTimes) {
        for time in &frame.passes {
            self.0.entry(time.pass).or_default().push(time.ms);
        }
        self.0.entry("(frame)").or_default().push(frame.frame_ms);
    }

    fn print(mut self) {
        for (pass, times) in &mut self.0 {
            times.sort_by(f64::total_cmp);
            println!("  pass {pass}: {:.2} ms", times[times.len() / 2]);
        }
    }
}

/// Leaves out effects, to find out which one makes a difference.
fn turn_off_effects(scene: &mut RenderScene, level: &Json) {
    let post = &mut scene.post_process;
    for effect in level["without"].elements() {
        match effect.as_str().unwrap_or_default() {
            "anti_aliasing" => post.anti_aliasing = AntiAliasingMode::None,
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
    let mut gpu = Gpu::open(GpuConfig {
        validation: true,
        shaders: shaders.into(),
        pipeline_cache_file: None,
    })?;
    if std::env::var_os("NO_RAYS").is_some() {
        gpu.ray_tracing = RayTracing::Unsupported;
    }
    let mut renderer = Renderer::new(gpu)?;
    let levels = Json::parse(&std::fs::read(levels)?)?;
    for (name, level) in levels.members() {
        let started = Instant::now();
        let mut runtime = open_level(root, level)?;
        renderer.finish_passes(runtime.assets().files().as_ref())?;
        let size = |key: &str| level[key].as_u32().expect("the size of a picture");
        let size = (size("width"), size("height"));
        let mut times = PassTimes::default();
        let mut draw =
            |renderer: &mut Renderer, runtime: &mut Runtime, tick, count| -> Outcome<()> {
                let mut scene = extract(runtime)?;
                place_camera(&mut scene, level, size, tick);
                turn_off_effects(&mut scene, level);
                for _ in 0..count {
                    renderer.draw(&scene, runtime.assets(), size)?;
                    times.add(renderer.gpu_times());
                }
                Ok(())
            };
        // C++ waits for the textures of decals and lights. The light of the probes must not start before.
        let mut loading = extract(&mut runtime)?;
        loading.post_process.gi.enabled = false;
        renderer.draw(&loading, runtime.assets(), size)?;
        while renderer.has_assets_left() {
            renderer.draw(&loading, runtime.assets(), size)?;
        }
        renderer.forget_last_frame();
        // Each tick is drawn, as particles and accumulated light go on from frame to frame.
        let ticks = level["ticks"].as_u32().unwrap_or(0);
        let save_every = level["save_every"].as_u32().unwrap_or(u32::MAX);
        for tick in 0..ticks {
            draw(&mut renderer, &mut runtime, tick, 1)?;
            if tick % save_every == save_every - 1 {
                let path = out.join(format!("{name}_{tick:04}.png"));
                save_png(&path, &renderer.read_picture()?, None)?;
            }
            play(&mut runtime, level, tick);
            runtime.step_frame()?;
        }
        // The first one has things that moved since the frame before.
        extract(&mut runtime)?;
        let frames = level["frames"].as_u32().expect("a number of frames");
        draw(&mut renderer, &mut runtime, ticks, frames)?;
        if level["settled"].as_bool().unwrap_or(false) {
            let mut scene = extract(&mut runtime)?;
            place_camera(&mut scene, level, size, ticks);
            turn_off_effects(&mut scene, level);
            let settling = Instant::now();
            renderer.settle(&scene, runtime.assets(), size)?;
            renderer.draw(&scene, runtime.assets(), size)?;
            let took = settling.elapsed().as_secs_f32();
            println!("  settled in {took:.1} s");
        }
        save_png(
            &out.join(format!("{name}.png")),
            &renderer.read_picture()?,
            None,
        )?;
        times.print();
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
