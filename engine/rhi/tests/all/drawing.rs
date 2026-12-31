use std::path::Path;

use plana_core::error::ErrorCode;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, Gpu, GpuConfig, GpuTimer, RayTracing, RenderRecipe, ShaderEntry, StorageBuffer,
};

use crate::{open_gpu, shader_compiler};

fn ways_to_draw() -> Option<(plana_rhi::Gpu, plana_rhi::RenderPipeline)> {
    let gpu = open_gpu()?;
    let targets = [Some(wgpu::TextureFormat::Rgba8Unorm.into())];
    let recipe = RenderRecipe {
        targets: &targets,
        ..RenderRecipe::fullscreen("Fxaa", "FragmentMain")
    };
    let pipeline = gpu.render_pipeline(&recipe).unwrap();
    Some((gpu, pipeline))
}

#[test]
fn a_fullscreen_pass_draws_what_its_shader_reads() {
    let Some((gpu, pipeline)) = ways_to_draw() else {
        return;
    };
    let source = gpu.target("source", (32, 16), wgpu::TextureFormat::Rgba8Unorm);
    let output = gpu.target("output", (32, 16), wgpu::TextureFormat::Rgba8Unorm);
    let group = pipeline
        .bind(&gpu, &[("Source", (&source.read_view).into())])
        .unwrap();
    let mut encoder = gpu
        .device
        .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
    let color = wgpu::Color {
        r: 1.0,
        g: 0.0,
        b: 0.0,
        a: 1.0,
    };
    for (target, load) in [(&source, color), (&output, wgpu::Color::BLACK)] {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: &target.view,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations {
                    load: wgpu::LoadOp::Clear(load),
                    store: wgpu::StoreOp::Store,
                },
            })],
            ..Default::default()
        });
        if std::ptr::eq(target, &raw const output) {
            pass.set_pipeline(&pipeline.pipeline);
            pass.set_bind_group(3, &group, &[]);
            pass.set_immediates(0, bytemuck::bytes_of(&[0.0f32, 1.0 / 32.0, 1.0 / 16.0]));
            pass.draw(0..3, 0..1);
        }
    }
    gpu.queue.submit([encoder.finish()]);
    let pixels = gpu.read_texture(&output.texture).unwrap();
    assert_eq!(pixels.len(), 32 * 16 * 4);
    for pixel in pixels.chunks(4) {
        assert!(
            pixel[0] >= 254 && pixel[1] <= 1 && pixel[2] <= 1,
            "{pixel:?}"
        );
    }
}

#[test]
fn frames_share_a_group_until_none_has_used_it_for_a_while() {
    let Some((gpu, pipeline)) = ways_to_draw() else {
        return;
    };
    let format = wgpu::TextureFormat::Rgba8Unorm;
    let [first, second] = ["first", "second"].map(|name| gpu.target(name, (32, 16), format));
    let group_with = |target: &plana_rhi::TargetTexture| {
        let source = [("Source", (&target.read_view).into())];
        pipeline.bind(&gpu, &source).unwrap()
    };
    let group = group_with(&first);
    assert_ne!(group_with(&second), group);
    for _ in 0..10 {
        gpu.end_frame(None).unwrap();
        assert_eq!(group_with(&first), group);
    }
    for _ in 0..10 {
        gpu.end_frame(None).unwrap();
    }
    assert_ne!(group_with(&first), group);
}

#[test]
fn a_missing_or_unknown_resource_is_named() {
    let Some((gpu, pipeline)) = ways_to_draw() else {
        return;
    };
    let error = pipeline.bind(&gpu, &[]).unwrap_err().to_string();
    assert!(error.contains("nothing is bound to Source"), "{error}");
    let buffer = StorageBuffer::<u32>::new(&gpu, "numbers");
    let resources = [("Sauce", BindResource::Buffer(&buffer.buffer))];
    let error = pipeline.bind(&gpu, &resources).unwrap_err().to_string();
    assert!(error.contains("no binding Sauce"), "{error}");
}

#[test]
fn an_entry_point_that_does_not_exist_is_named() {
    let Some(gpu) = open_gpu() else {
        return;
    };
    let error = gpu.compute_pipeline(&ShaderEntry::new("CullInstances", "Nothing"));
    let error = error.err().unwrap().to_string();
    assert!(error.contains("no entry point Nothing"), "{error}");
}

#[test]
fn a_lost_device_tells_its_pass_once_the_card_had_stopped_before() {
    let folder = tempfile::tempdir().unwrap();
    let first = lose_device(folder.path());
    let Some(first) = first else { return };
    assert!(!first.contains("come to the pass"), "{first}");
    let second = lose_device(folder.path()).unwrap();
    assert!(second.contains("come to the pass 'depth'"), "{second}");
}

/// What the engine tells of it. `None` on a machine that cannot draw.
fn lose_device(cache_folder: &Path) -> Option<String> {
    let config = GpuConfig {
        validation: true,
        shaders: shader_compiler()?.into(),
        cache_folder: Some(cache_folder.to_owned()),
    };
    let gpu = Gpu::open(config).unwrap();
    let buffer = gpu.device.create_buffer(&wgpu::BufferDescriptor {
        label: None,
        size: 4,
        usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
        mapped_at_creation: false,
    });
    buffer.map_async(wgpu::MapMode::Read, .., |_| panic!("the device is lost"));
    let mut timer = GpuTimer::new(&gpu);
    let mut encoder = gpu.frame_encoder();
    timer.lap(&mut encoder, "depth");
    timer.lap(&mut encoder, "fog");
    let never_run = encoder.finish();
    let error = gpu.end_frame(None).unwrap_err();
    drop(never_run);
    assert_eq!(error.code, ErrorCode::DeviceLost);
    assert!(error.message.contains("the device is lost"), "{error}");
    gpu.end_frame(None).unwrap();
    Some(error.message)
}

#[test]
fn a_card_without_ray_tracing_is_asked_for_no_layout_with_rays() {
    const RAYS: u32 = 4;
    let Some(mut gpu) = open_gpu() else {
        return;
    };
    // It uses no rays, but declares them with everything else that passes share.
    let has_rays = |gpu: &plana_rhi::Gpu| {
        let targets = [Some(wgpu::TextureFormat::Rgba8Unorm.into())];
        let recipe = RenderRecipe {
            targets: &targets,
            ..RenderRecipe::fullscreen("ToneMap", "FragmentMain")
        };
        let pipeline = gpu.render_pipeline(&recipe).unwrap();
        pipeline.shared_group(RAYS).is_ok()
    };
    assert_eq!(has_rays(&gpu), gpu.ray_tracing == RayTracing::Supported);
    gpu.ray_tracing = RayTracing::Unsupported;
    assert!(!has_rays(&gpu));
}
