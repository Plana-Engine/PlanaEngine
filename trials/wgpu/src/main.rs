//! trial <vulkan|wgpu-vulkan|wgpu-dx12|wgpu-metal> <native|portable> <indirect|direct> [options]
//!   --scene FILE  --bricks N  --size WxH  --frames N  --picture FILE  --at 0..1
//!   --rays nothing|objects|skinned|skinned-rebuilt
//!   --particles N    bricks that a compute shader moves; it also writes where the rays meet them
//!   --steps N        frames drawn before the one in the picture, so that the particles are on their way
//! Prints one JSON line: medians over the measured frames, in milliseconds.
use std::time::Instant;
use trial::gpu::{self, Kind, Mode};
use trial::scene::{Rays, SPANS, Scene, camera};
use trial::vk;

struct Options {
    api: String,
    kind: Kind,
    mode: Mode,
    rays: Rays,
    scene: String,
    bricks: usize,
    size: (u32, u32),
    frames: usize,
    warm_up: usize,
    picture: Option<String>,
    at: f32,
    checks: bool,
    anisotropy: u16,
    view: Option<Vec<f32>>,
    particles: usize,
    steps: usize,
}

impl Options {
    fn still(&self) -> (glam::Vec3, glam::Vec3) {
        self.view.as_ref().map_or(camera(self.at), |v| (glam::Vec3::from_slice(v), glam::Vec3::from_slice(&v[3..])))
    }
}

/// Milliseconds of CPU time this thread has used; waiting for the GPU does not count.
#[cfg(unix)]
fn thread_ms() -> f64 {
    let mut t = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_THREAD_CPUTIME_ID, &mut t) };
    t.tv_sec as f64 * 1e3 + t.tv_nsec as f64 / 1e6
}
#[cfg(windows)]
fn thread_ms() -> f64 {
    use windows_sys::Win32::System::Threading::{GetCurrentThread, GetThreadTimes};
    let mut t = [windows_sys::Win32::Foundation::FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 }; 4];
    let [a, b, c, d] = &mut t;
    unsafe { GetThreadTimes(GetCurrentThread(), a, b, c, d) };
    [t[2], t[3]].iter().map(|f| ((f.dwHighDateTime as u64) << 32 | f.dwLowDateTime as u64) as f64 / 1e4).sum()
}

fn percentile(values: &mut [f64], at: f64) -> f64 {
    values.sort_by(f64::total_cmp);
    if values.is_empty() { f64::NAN } else { values[((values.len() - 1) as f64 * at) as usize] }
}

fn main() {
    let mut words = std::env::args().skip(1);
    let api = words.next().expect("api");
    let kind = if words.next().as_deref() == Some("native") { Kind::Native } else { Kind::Portable };
    let mode = if words.next().as_deref() == Some("direct") { Mode::Direct } else { Mode::Indirect };
    let mut o = Options {
        api,
        kind,
        mode,
        rays: Rays::Off,
        scene: "scene.bin".into(),
        bricks: usize::MAX,
        size: (1920, 1080),
        frames: 600,
        warm_up: 60,
        picture: None,
        at: 0.0,
        checks: true,
        anisotropy: 8,
        view: None,
        particles: 0,
        steps: 0,
    };
    while let Some(word) = words.next() {
        let mut value = || words.next().expect("a value");
        match word.as_str() {
            "--scene" => o.scene = value(),
            "--bricks" => o.bricks = value().parse().unwrap(),
            "--frames" => o.frames = value().parse().unwrap(),
            "--warm-up" => o.warm_up = value().parse().unwrap(),
            "--picture" => o.picture = Some(value()),
            "--at" => o.at = value().parse().unwrap(),
            "--view" => o.view = Some(value().split(',').map(|v| v.parse().unwrap()).collect()),
            "--anisotropy" => o.anisotropy = value().parse().unwrap(),
            "--particles" => o.particles = value().parse().unwrap(),
            "--steps" => o.steps = value().parse().unwrap(),
            "--rays" => {
                o.rays = match value().as_str() {
                    "nothing" => Rays::Nothing,
                    "objects" => Rays::Objects,
                    "skinned" => Rays::Skinned,
                    "skinned-rebuilt" => Rays::SkinnedRebuilt,
                    other => panic!("unknown rays {other}"),
                }
            }
            "--unchecked" => o.checks = false,
            "--size" => {
                let text = value();
                let (w, h) = text.split_once('x').unwrap();
                o.size = (w.parse().unwrap(), h.parse().unwrap());
            }
            other => panic!("unknown option {other}"),
        }
    }
    let mut scene = Scene::read(&std::fs::read(&o.scene).expect("scene file"), o.bricks.min(1 << 24));
    scene.anisotropy = o.anisotropy;
    if o.particles > 0 {
        assert!(o.kind == Kind::Native && o.rays != Rays::Off, "particles need native shaders and rays");
        scene.add_particles(o.particles);
    }
    let (result, picture, adapter) = if o.api == "vulkan" { run_vulkan(&o, &scene) } else { run_wgpu(&o, &scene) };
    if let Some(path) = &o.picture {
        image::save_buffer(path, &picture.unwrap(), o.size.0, o.size.1, image::ColorType::Rgba8).unwrap();
    }
    let [mut cpu, mut gpu, mut wall, thread, mut builds, mut light, passes @ .., mut particles] = result;
    println!(
        "{}",
        serde_json::json!({
            "api": o.api, "kind": format!("{:?}", o.kind), "mode": format!("{:?}", o.mode), "rays": format!("{:?}", o.rays), "adapter": adapter,
            "size": [o.size.0, o.size.1], "instances": scene.instances.len(), "particles": scene.particles, "frames": wall.len(), "checks": o.checks,
            "cpu_ms": percentile(&mut cpu, 0.5), "cpu_p95_ms": percentile(&mut cpu, 0.95),
            "gpu_ms": percentile(&mut gpu, 0.5), "gpu_p95_ms": percentile(&mut gpu, 0.95),
            "particles_ms": percentile(&mut particles, 0.5),
            "build_ms": percentile(&mut builds, 0.5), "light_ms": percentile(&mut light, 0.5),
            "cull_shadow_depth_surface_output_ms": passes.map(|mut p| percentile(&mut p, 0.5)),
            "thread_ms": thread.first().map_or(f64::NAN, |t| t / wall.len() as f64),
            "wall_ms": percentile(&mut wall, 0.5),
        })
    );
}

/// Record and submit, GPU, whole frame, the CPU time of this thread over all measured frames, and on the GPU the
/// building of the ray tracing structures, the light pass, the other passes and the particles.
type Times = [Vec<f64>; 12];

fn run_vulkan(o: &Options, scene: &Scene) -> (Times, Option<Vec<u8>>, String) {
    let mut renderer = vk::Renderer::new(o.kind, o.mode, o.rays, scene, o.size);
    let mut times: Times = Default::default();
    let mut last = Instant::now();
    let mut thread = 0.0;
    for index in 0..o.frames + if o.frames > 0 { o.warm_up } else { 0 } {
        let gpu = renderer.wait();
        let start = Instant::now();
        let (eye, target) = camera(index as f32 / 600.0 % 1.0);
        renderer.render(&scene.frame(eye, target, o.size.0, o.size.1), false);
        let end = Instant::now();
        if index == o.warm_up {
            thread = thread_ms();
        }
        if index >= o.warm_up {
            times[0].push((end - start).as_secs_f64() * 1e3);
            if let Some(spans) = gpu {
                times[1].push(spans[0]);
                times[4..].iter_mut().zip(&spans[1..]).for_each(|(to, span)| to.push(*span));
            }
            times[2].push((end - last).as_secs_f64() * 1e3);
        }
        last = end;
    }
    times[3].push(thread_ms() - thread);
    let picture = o.picture.as_ref().map(|_| {
        let (eye, target) = o.still();
        let frame = scene.frame(eye, target, o.size.0, o.size.1);
        for _ in 0..o.steps {
            renderer.wait();
            renderer.render(&frame, false);
        }
        renderer.picture(&frame)
    });
    (times, picture, renderer.adapter.clone())
}

fn run_wgpu(o: &Options, scene: &Scene) -> (Times, Option<Vec<u8>>, String) {
    let backends = match o.api.as_str() {
        "wgpu-vulkan" => wgpu::Backends::VULKAN,
        "wgpu-dx12" => wgpu::Backends::DX12,
        "wgpu-metal" => wgpu::Backends::METAL,
        other => panic!("unknown api {other}"),
    };
    let mut description = wgpu::InstanceDescriptor::new_without_display_handle();
    description.backends = backends;
    // On Direct3D 12, wgpu fills in the first instance of an indirect draw only together with this check.
    description.flags = match backends {
        wgpu::Backends::DX12 => wgpu::InstanceFlags::VALIDATION_INDIRECT_CALL,
        _ if std::env::var_os("TRIAL_VALIDATE").is_some() => wgpu::InstanceFlags::VALIDATION,
        _ => wgpu::InstanceFlags::empty(),
    };
    let instance = wgpu::Instance::new(description);
    let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::HighPerformance,
        ..Default::default()
    }))
    .expect("no adapter");
    let mut features =
        adapter.features() & (wgpu::Features::TIMESTAMP_QUERY | wgpu::Features::INDIRECT_FIRST_INSTANCE);
    if o.kind == Kind::Native {
        features |= gpu::NATIVE_FEATURES;
    }
    let mut experimental = wgpu::ExperimentalFeatures::disabled();
    if o.rays != Rays::Off {
        features |= gpu::RAY_FEATURES;
        // SAFETY: that is what this trial is for.
        experimental = unsafe { wgpu::ExperimentalFeatures::enabled() };
    }
    let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
        required_features: features,
        experimental_features: experimental,
        required_limits: adapter.limits(),
        ..Default::default()
    }))
    .expect("no device");
    let format = wgpu::TextureFormat::Rgba8Unorm;
    let output = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("output"),
        size: wgpu::Extent3d { width: o.size.0, height: o.size.1, depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format,
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
        view_formats: &[],
        texture_binding_view_dimension: None,
    });
    let output_view = output.create_view(&Default::default());
    let period = queue.get_timestamp_period() as f64;
    let checks = if o.checks { Default::default() } else { wgpu::ShaderRuntimeChecks::unchecked() };
    let mut renderer = gpu::Renderer::new(device.clone(), queue.clone(), o.kind, o.mode, o.rays, scene, o.size, format, checks);
    let mut times: Times = Default::default();
    let mut waiting = std::collections::VecDeque::new();
    let mut last = Instant::now();
    let mut thread = 0.0;
    let frames = o.frames + if o.frames > 0 { o.warm_up } else { 0 };
    for index in 0..frames {
        // Two frames in flight, as in vk.rs. The time wgpu spends looking after finished work counts as CPU time.
        let mut gpu = None;
        if waiting.len() == 2 {
            let (submission, buffer): (Option<wgpu::SubmissionIndex>, Option<wgpu::Buffer>) = waiting.pop_front().unwrap();
            if let Some(buffer) = &buffer {
                buffer.slice(..).map_async(wgpu::MapMode::Read, |r| r.unwrap());
            }
            device.poll(wgpu::PollType::Wait { submission_index: submission, timeout: None }).unwrap();
            if let Some(buffer) = buffer {
                let bytes = buffer.slice(..).get_mapped_range().unwrap().to_vec();
                buffer.unmap();
                let ticks: Vec<u64> = bytes.chunks(8).map(|c| u64::from_le_bytes(c.try_into().unwrap())).collect();
                let between = |a: usize, b: usize| ticks[b].saturating_sub(ticks[a]) as f64 * period / 1e6;
                gpu = Some(SPANS.map(|(a, b)| between(a, b)));
            }
        }
        let start = Instant::now();
        let (eye, target) = camera(index as f32 / 600.0 % 1.0);
        let (submission, buffer) = renderer.render(&scene.frame(eye, target, o.size.0, o.size.1), &output_view);
        let end = Instant::now();
        waiting.push_back((submission, buffer));
        if index == o.warm_up {
            thread = thread_ms();
        }
        if index >= o.warm_up {
            times[0].push((end - start).as_secs_f64() * 1e3);
            if let Some(spans) = gpu {
                times[1].push(spans[0]);
                times[4..].iter_mut().zip(&spans[1..]).for_each(|(to, span)| to.push(*span));
            }
            times[2].push((end - last).as_secs_f64() * 1e3);
        }
        last = end;
    }
    times[3].push(thread_ms() - thread);
    let picture = o.picture.as_ref().map(|_| {
        let (eye, target) = o.still();
        for _ in 0..=o.steps {
            renderer.render(&scene.frame(eye, target, o.size.0, o.size.1), &output_view);
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        }
        let stride = (o.size.0 * 4).next_multiple_of(256);
        let buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (stride * o.size.1) as u64,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = device.create_command_encoder(&Default::default());
        let layout =
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(stride), rows_per_image: None };
        encoder.copy_texture_to_buffer(
            output.as_image_copy(),
            wgpu::TexelCopyBufferInfo { buffer: &buffer, layout },
            output.size(),
        );
        queue.submit([encoder.finish()]);
        buffer.slice(..).map_async(wgpu::MapMode::Read, |r| r.unwrap());
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        let bytes = buffer.slice(..).get_mapped_range().unwrap().to_vec();
        bytes.chunks(stride as usize).flat_map(|row| row[..o.size.0 as usize * 4].to_vec()).collect()
    });
    let info = adapter.get_info();
    (times, picture, format!("{} ({:?})", info.name, info.backend))
}
