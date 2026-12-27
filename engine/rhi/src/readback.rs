//! Numbers from the GPU for later frames, so that no frame waits for them.

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};

use plana_core::bail;
use plana_core::error::Result;

use crate::Gpu;

/// A copy of a part of a buffer on its way to the CPU.
pub struct Readback {
    copy: wgpu::Buffer,
    has_arrived: Arc<AtomicBool>,
}

impl Readback {
    /// Copies `count` whole numbers from `first` on when the commands run.
    pub fn record(
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        source: &wgpu::Buffer,
        first: u32,
        count: u32,
    ) -> Self {
        const WORD_BYTES: u64 = size_of::<u32>() as u64;
        let bytes = u64::from(count) * WORD_BYTES;
        let copy = gpu.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("read back"),
            size: bytes,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        encoder.copy_buffer_to_buffer(source, u64::from(first) * WORD_BYTES, &copy, 0, bytes);
        let has_arrived = Arc::new(AtomicBool::new(false));
        let arrived = Arc::clone(&has_arrived);
        encoder.map_buffer_on_submit(&copy, wgpu::MapMode::Read, .., move |result| {
            arrived.store(result.is_ok(), Ordering::Release);
        });
        Self { copy, has_arrived }
    }

    /// `None` while the GPU still works on it.
    pub fn words(&self, gpu: &Gpu) -> Result<Option<Vec<u32>>> {
        if let Err(error) = gpu.device.poll(wgpu::PollType::Poll) {
            bail!("The graphics device gave nothing back: {error}");
        }
        if !self.has_arrived.load(Ordering::Acquire) {
            return Ok(None);
        }
        match self.copy.get_mapped_range(..) {
            Ok(view) => Ok(Some(bytemuck::pod_collect_to_vec(&view))),
            Err(error) => bail!("The graphics device gave nothing back: {error}"),
        }
    }
}
