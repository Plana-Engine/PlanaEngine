//! Measures only. Never commit it.
use std::time::{Duration, Instant};

use plana_rhi::wgpu;

use crate::pictures::open_renderer;

const MB: u64 = 1 << 20;

fn ms(time: Duration) -> f64 {
    time.as_secs_f64() * 1000.0
}

fn make(device: &wgpu::Device, bytes: u64) -> wgpu::Buffer {
    device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("zz"),
        size: bytes,
        usage: wgpu::BufferUsages::STORAGE
            | wgpu::BufferUsages::VERTEX
            | wgpu::BufferUsages::COPY_DST
            | wgpu::BufferUsages::COPY_SRC,
        mapped_at_creation: false,
    })
}

#[test]
fn zz_growth() {
    let Some(renderer) = open_renderer() else {
        return;
    };
    let gpu = renderer.gpu();
    let device = &gpu.device;
    let wait = || device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    println!("ZZ {} limit {} MB", gpu.adapter.name, gpu.memory_limit_bytes / MB);
    for round in 0..3 {
        for size in [32, 128, 256, 512, 1024] {
            let old = make(device, size * MB);
            let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            encoder.clear_buffer(&old, 0, None);
            gpu.queue.submit([encoder.finish()]);
            wait();
            let start = Instant::now();
            let new = make(device, 2 * size * MB);
            let made = start.elapsed();
            let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            encoder.copy_buffer_to_buffer(&old, 0, &new, 0, old.size());
            gpu.queue.submit([encoder.finish()]);
            let submitted = start.elapsed();
            wait();
            let done = start.elapsed();
            drop((old, new));
            wait();
            // The same on another thread, while this one keeps writing small pieces.
            let other = device.clone();
            let (sender, receiver) = std::sync::mpsc::channel();
            let small = make(device, MB);
            let piece = vec![1_u8; 65536];
            let thread = std::thread::spawn(move || {
                let start = Instant::now();
                let buffer = make(&other, 2 * size * MB);
                sender.send((buffer, start.elapsed())).unwrap();
            });
            let mut longest = Duration::ZERO;
            let made_there = loop {
                let start = Instant::now();
                gpu.queue.write_buffer(&small, 0, &piece);
                let one = make(device, 65536);
                gpu.queue.submit([]);
                longest = longest.max(start.elapsed());
                drop(one);
                if let Ok((_, time)) = receiver.try_recv() {
                    break time;
                }
            };
            thread.join().unwrap();
            wait();
            println!(
                "ZZ round {round}: {size} -> {} MB: made {:.2}, submitted {:.2}, copied {:.2} ms; other thread {:.2} ms, longest step here meanwhile {:.2} ms",
                2 * size, ms(made), ms(submitted), ms(done), ms(made_there), ms(longest)
            );
        }
    }
    // The table of textures.
    for count in [500_u32, 1000, 2000, 4096] {
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: true },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: std::num::NonZeroU32::new(4096),
            }],
        });
        let views: Vec<_> = (0..count)
            .map(|_| {
                let texture = device.create_texture(&wgpu::TextureDescriptor {
                    label: None,
                    size: wgpu::Extent3d { width: 4, height: 4, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: wgpu::TextureFormat::Rgba8Unorm,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                    view_formats: &[],
                    texture_binding_view_dimension: None,
                });
                texture.create_view(&wgpu::TextureViewDescriptor::default())
            })
            .collect();
        let views: Vec<_> = views.iter().collect();
        let mut times: Vec<_> = (0..20)
            .map(|_| {
                let start = Instant::now();
                let _group = device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: None,
                    layout: &layout,
                    entries: &[wgpu::BindGroupEntry {
                        binding: 0,
                        resource: wgpu::BindingResource::TextureViewArray(&views),
                    }],
                });
                ms(start.elapsed())
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!("ZZ table of {count}: {:.3} ms, slowest {:.3} ms", times[10], times[19]);
    }
    // One texture that becomes sharper.
    for side in [512_u32, 1024, 2048, 4096] {
        let pixels = vec![7_u8; (side * side) as usize];
        let mut times: Vec<_> = (0..10)
            .map(|_| {
                let start = Instant::now();
                let texture = device.create_texture(&wgpu::TextureDescriptor {
                    label: None,
                    size: wgpu::Extent3d { width: side, height: side, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: wgpu::TextureFormat::Bc7RgbaUnorm,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                    view_formats: &[],
                    texture_binding_view_dimension: None,
                });
                gpu.queue.write_texture(
                    texture.as_image_copy(),
                    &pixels,
                    wgpu::TexelCopyBufferLayout {
                        offset: 0,
                        bytes_per_row: Some(side * 4),
                        rows_per_image: None,
                    },
                    texture.size(),
                );
                gpu.queue.submit([]);
                let time = ms(start.elapsed());
                wait();
                time
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!("ZZ BC7 texture {side}: {:.2} ms, slowest {:.2} ms", times[5], times[9]);
    }
}
