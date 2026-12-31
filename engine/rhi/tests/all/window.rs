use plana_core::measuring::Measuring;
use plana_platform::platform::{Platform, PlatformConfig, PlatformMode};
use plana_rhi::wgpu;
use plana_rhi::{Gpu, GpuConfig, GpuTimer, VSync, WindowSurface};

use crate::shader_compiler;

/// `None` on a machine without a screen or one that cannot draw.
fn open_window() -> Option<(Platform, Gpu, WindowSurface)> {
    let config = PlatformConfig {
        mode: PlatformMode::Window,
        ..Default::default()
    };
    let shaders = shader_compiler()?.into();
    let platform = Platform::new(config)
        .inspect_err(|error| println!("SKIP: {error}"))
        .ok()?;
    let config = GpuConfig {
        validation: true,
        shaders,
        pipeline_cache_file: None,
    };
    let window = platform.drawable_window()?;
    let (gpu, surface) = Gpu::open_for_window(config, window, VSync::Off).unwrap();
    Some((platform, gpu, surface))
}

/// Whether there was a picture to draw into.
fn draw(gpu: &Gpu, surface: &mut WindowSurface, size: (u32, u32), timer: &mut GpuTimer) -> bool {
    let Some(picture) = surface.next_picture(gpu, size).unwrap() else {
        return false;
    };
    let mut encoder = gpu
        .device
        .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
    timer.start(&mut encoder);
    encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        color_attachments: &[Some(wgpu::RenderPassColorAttachment {
            view: &picture.view,
            depth_slice: None,
            resolve_target: None,
            ops: wgpu::Operations::default(),
        })],
        ..Default::default()
    });
    timer.lap(&mut encoder, "clear");
    timer.finish(gpu, &mut encoder);
    let commands = gpu.queue.submit([encoder.finish()]);
    timer.submitted();
    picture.show(gpu);
    gpu.end_frame(commands).unwrap();
    true
}

#[test]
fn a_window_shows_pictures_through_resizing_and_minimizing() {
    let Some((platform, gpu, mut surface)) = open_window() else {
        return;
    };
    let size = (platform.window_width(), platform.window_height());
    let mut timer = GpuTimer::new(&gpu);
    assert!(draw(&gpu, &mut surface, size, &mut timer));
    let _measuring = Measuring::start();
    for _ in 0..5 {
        assert!(draw(&gpu, &mut surface, size, &mut timer));
    }
    assert_eq!(timer.latest().passes[0].pass, "clear");
    assert!(!draw(&gpu, &mut surface, (0, 0), &mut timer));
    assert!(draw(&gpu, &mut surface, size, &mut timer));
    let halves = (size.0 / 2, size.1 / 2);
    assert!(draw(&gpu, &mut surface, halves, &mut timer));
    assert!(draw(&gpu, &mut surface, size, &mut timer));
}
