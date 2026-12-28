//! Many lists in one GPU buffer, so that shaders and draws reach all of them without binding anything anew.

use std::ops::Range;

use bytemuck::NoUninit;
use plana_core::bail;
use plana_core::error::Result;
use plana_rhi::{Gpu, wgpu};

/// Hands out places in a list without an end. The same requests always get the same places.
#[derive(Debug, Default)]
pub struct RangeAllocator {
    /// Sorted, with something in use between any two of them and behind the last.
    free: Vec<Range<u32>>,
    used_end: u32,
}

impl RangeAllocator {
    /// None when places no longer fit a `u32`.
    pub fn allocate(&mut self, count: u32) -> Option<Range<u32>> {
        if count == 0 {
            return Some(0..0);
        }
        if let Some(at) = self
            .free
            .iter()
            .position(|free| free.len() >= count as usize)
        {
            let start = self.free[at].start;
            self.free[at].start += count;
            if self.free[at].is_empty() {
                self.free.remove(at);
            }
            return Some(start..start + count);
        }
        let start = self.used_end;
        self.used_end = start.checked_add(count)?;
        Some(start..self.used_end)
    }

    pub fn free(&mut self, range: Range<u32>) {
        if range.is_empty() {
            return;
        }
        let at = self.free.partition_point(|free| free.start < range.start);
        self.free.insert(at, range);
        if at + 1 < self.free.len() && self.free[at].end == self.free[at + 1].start {
            self.free[at].end = self.free.remove(at + 1).end;
        }
        if at > 0 && self.free[at - 1].end == self.free[at].start {
            self.free[at - 1].end = self.free.remove(at).end;
        }
        if let Some(last) = self.free.pop_if(|last| last.end == self.used_end) {
            self.used_end = last.start;
        }
    }

    pub fn used_end(&self) -> u32 {
        self.used_end
    }
}

/// A buffer that grows and keeps what is in it.
pub struct Arena<T> {
    pub buffer: wgpu::Buffer,
    label: &'static str,
    capacity: u32,
    ranges: RangeAllocator,
    /// Instances of this frame may still name them.
    freed: Vec<Range<u32>>,
    element: std::marker::PhantomData<fn(T)>,
}

impl<T: NoUninit> Arena<T> {
    const ELEMENT_BYTES: u64 = size_of::<T>() as u64;

    pub fn new(gpu: &Gpu, label: &'static str, usage: wgpu::BufferUsages, capacity: u32) -> Self {
        let usage = usage
            | wgpu::BufferUsages::STORAGE
            | wgpu::BufferUsages::COPY_DST
            | wgpu::BufferUsages::COPY_SRC;
        Self {
            buffer: Self::create(gpu, label, usage, capacity),
            label,
            capacity,
            ranges: RangeAllocator::default(),
            freed: Vec::new(),
            element: std::marker::PhantomData,
        }
    }

    fn create(gpu: &Gpu, label: &str, usage: wgpu::BufferUsages, capacity: u32) -> wgpu::Buffer {
        gpu.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: u64::from(capacity) * Self::ELEMENT_BYTES,
            usage,
            mapped_at_creation: false,
        })
    }

    /// The numbers in the new places are anything.
    pub fn allocate(&mut self, gpu: &Gpu, count: u32) -> Result<Range<u32>> {
        let limits = gpu.device.limits();
        let most_bytes = limits
            .max_buffer_size
            .min(limits.max_storage_buffer_binding_size);
        let most = (most_bytes / Self::ELEMENT_BYTES).min(u64::from(u32::MAX)) as u32;
        let range = self.ranges.allocate(count);
        let Some(range) = range.clone().filter(|_| self.ranges.used_end() <= most) else {
            self.ranges.free(range.unwrap_or_default());
            bail!(
                "No room for {count} more elements in the GPU buffer '{}'.",
                self.label
            );
        };
        let needed = self.ranges.used_end();
        if needed > self.capacity {
            self.grow(gpu, needed.max(self.capacity.saturating_mul(2)).min(most));
        }
        Ok(range)
    }

    fn grow(&mut self, gpu: &Gpu, capacity: u32) {
        let larger = Self::create(gpu, self.label, self.buffer.usage(), capacity);
        let mut encoder = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        encoder.copy_buffer_to_buffer(&self.buffer, 0, &larger, 0, self.buffer.size());
        // At once: what was written so far goes to the old buffer before the copy, what follows to the new one.
        gpu.queue.submit([encoder.finish()]);
        self.buffer = larger;
        self.capacity = capacity;
    }

    pub fn upload(&mut self, gpu: &Gpu, values: &[T]) -> Result<Range<u32>> {
        let range = self.allocate(gpu, values.len() as u32)?;
        if !values.is_empty() {
            let offset = u64::from(range.start) * Self::ELEMENT_BYTES;
            gpu.queue
                .write_buffer(&self.buffer, offset, bytemuck::cast_slice(values));
        }
        Ok(range)
    }

    /// Behind the last range in use.
    pub fn used_end(&self) -> u32 {
        self.ranges.used_end()
    }

    /// Others get the range from the next frame on.
    pub fn free(&mut self, range: Range<u32>) {
        self.freed.push(range);
    }

    /// Returns what was freed since the last call. Others may get these places from now on.
    pub fn begin_frame(&mut self) -> Vec<Range<u32>> {
        for range in &self.freed {
            self.ranges.free(range.clone());
        }
        std::mem::take(&mut self.freed)
    }
}
