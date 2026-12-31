//! Many lists in one GPU buffer, so that shaders and draws reach all of them without binding anything anew.

use std::ops::Range;

use bytemuck::NoUninit;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::sections;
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

    /// How many places lie free before the last one in use.
    pub fn gaps(&self) -> u32 {
        self.free.iter().map(|free| free.end - free.start).sum()
    }
}

/// How full a buffer is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BufferFill {
    pub name: &'static str,
    pub used_bytes: u64,
    /// Free, but between things in use, so that only what is small enough fits in.
    pub gap_bytes: u64,
    pub size_bytes: u64,
    /// The graphics card has no larger buffers. What does not fit into it is not drawn.
    pub limit_bytes: u64,
}

/// The buffer that an arena moves into, a piece in each frame.
struct Growth {
    larger: wgpu::Buffer,
    moved_bytes: u64,
}

/// A buffer that grows and keeps what is in it.
pub struct Arena<T> {
    pub buffer: wgpu::Buffer,
    label: &'static str,
    ranges: RangeAllocator,
    /// Shaders change what is in them at any time.
    written_by_gpu: Vec<Range<u32>>,
    /// Instances of this frame may still name them.
    freed: Vec<Range<u32>>,
    growth: Option<Growth>,
    element: std::marker::PhantomData<fn(T)>,
}

impl<T: NoUninit> Arena<T> {
    const ELEMENT_BYTES: u64 = size_of::<T>() as u64;
    /// About a third of a millisecond on a fast graphics card, where a whole gigabyte takes longer than a frame.
    const MOVED_BYTES_PER_FRAME: u64 = 16 << 20;

    pub fn new(gpu: &Gpu, label: &'static str, usage: wgpu::BufferUsages, capacity: u32) -> Self {
        let usage = usage
            | wgpu::BufferUsages::STORAGE
            | wgpu::BufferUsages::COPY_DST
            | wgpu::BufferUsages::COPY_SRC;
        Self {
            buffer: Self::create(gpu, label, usage, capacity),
            label,
            ranges: RangeAllocator::default(),
            written_by_gpu: Vec::new(),
            freed: Vec::new(),
            growth: None,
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

    fn capacity(buffer: &wgpu::Buffer) -> u32 {
        (buffer.size() / Self::ELEMENT_BYTES) as u32
    }

    fn largest_capacity(gpu: &Gpu) -> u32 {
        let limits = gpu.device.limits();
        let most_bytes = limits
            .max_buffer_size
            .min(limits.max_storage_buffer_binding_size);
        (most_bytes / Self::ELEMENT_BYTES).min(u64::from(u32::MAX)) as u32
    }

    fn start_growth(&self, gpu: &Gpu, needed: u32) -> Growth {
        let capacity = Self::capacity(&self.buffer);
        let larger = needed.max(capacity.saturating_add(capacity / 2));
        let larger = larger.min(Self::largest_capacity(gpu));
        let usage = self.buffer.usage();
        let larger = sections::time("render.grow_buffer", || {
            Self::create(gpu, self.label, usage, larger)
        });
        Growth {
            larger,
            moved_bytes: 0,
        }
    }

    /// Moves up to this many bytes more, and switches to the larger buffer when all are there.
    fn grow(&mut self, gpu: &Gpu, mut growth: Growth, most_bytes: u64) {
        let capacity = Self::capacity(&self.buffer);
        let used_bytes = u64::from(self.ranges.used_end().min(capacity)) * Self::ELEMENT_BYTES;
        let mut encoder = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        let mut copy = |start: u64, end: u64| {
            encoder.copy_buffer_to_buffer(&self.buffer, start, &growth.larger, start, end - start);
        };
        let start = growth.moved_bytes;
        let end = used_bytes.min(start.saturating_add(most_bytes));
        if start < end {
            copy(start, end);
        }
        let has_all = end == used_bytes;
        if has_all {
            for range in &self.written_by_gpu {
                let start = u64::from(range.start) * Self::ELEMENT_BYTES;
                copy(start, start + range.len() as u64 * Self::ELEMENT_BYTES);
            }
        }
        // At once: what was written so far goes to the old buffer before the copy, what follows to the new one.
        gpu.queue.submit([encoder.finish()]);
        if has_all {
            self.buffer = growth.larger;
        } else {
            growth.moved_bytes = end;
            self.growth = Some(growth);
        }
    }

    fn place(&mut self, gpu: &Gpu, count: u32) -> Result<Range<u32>> {
        let most = Self::largest_capacity(gpu);
        let range = self.ranges.allocate(count);
        let Some(range) = range.clone().filter(|_| self.ranges.used_end() <= most) else {
            self.ranges.free(range.unwrap_or_default());
            bail!(
                "No room for {count} more elements in the GPU buffer '{}'.",
                self.label
            );
        };
        let needed = self.ranges.used_end();
        if needed > Self::capacity(&self.buffer) {
            let started = self.growth.take();
            let growth = started
                .filter(|growth| needed <= Self::capacity(&growth.larger))
                .unwrap_or_else(|| self.start_growth(gpu, needed));
            self.grow(gpu, growth, u64::MAX);
        }
        Ok(range)
    }

    /// Room for what shaders write. The numbers in it are anything at first.
    pub fn allocate(&mut self, gpu: &Gpu, count: u32) -> Result<Range<u32>> {
        let range = self.place(gpu, count)?;
        self.written_by_gpu
            .extend(std::iter::once(range.clone()).filter(|range| !range.is_empty()));
        Ok(range)
    }

    /// Shaders must only read these places.
    pub fn upload(&mut self, gpu: &Gpu, values: &[T]) -> Result<Range<u32>> {
        let range = self.place(gpu, values.len() as u32)?;
        if !values.is_empty() {
            let offset = u64::from(range.start) * Self::ELEMENT_BYTES;
            let larger = self.growth.as_ref().map(|growth| &growth.larger);
            for buffer in std::iter::once(&self.buffer).chain(larger) {
                gpu.queue
                    .write_buffer(buffer, offset, bytemuck::cast_slice(values));
            }
        }
        Ok(range)
    }

    pub fn fill(&self, gpu: &Gpu) -> BufferFill {
        let bytes = |count: u32| u64::from(count) * Self::ELEMENT_BYTES;
        let gaps = self.ranges.gaps();
        BufferFill {
            name: self.label,
            used_bytes: bytes(self.ranges.used_end() - gaps),
            gap_bytes: bytes(gaps),
            size_bytes: self.buffer.size(),
            limit_bytes: bytes(Self::largest_capacity(gpu)),
        }
    }

    /// Behind the last range in use.
    pub fn used_end(&self) -> u32 {
        self.ranges.used_end()
    }

    /// Others get the range from the next frame on.
    pub fn free(&mut self, range: Range<u32>) {
        self.freed.push(range);
    }

    /// Grows at once until this many times what is used fits: a larger buffer takes the graphics driver milliseconds.
    pub fn leave_room(&mut self, gpu: &Gpu, times_used: f64) {
        let wanted = f64::from(self.ranges.used_end()) * times_used;
        let wanted = wanted.min(f64::from(Self::largest_capacity(gpu))) as u32;
        if wanted <= Self::capacity(&self.buffer) {
            return;
        }
        let started = self.growth.take();
        let growth = started
            .filter(|growth| wanted <= Self::capacity(&growth.larger))
            .unwrap_or_else(|| self.start_growth(gpu, wanted));
        self.grow(gpu, growth, u64::MAX);
    }

    /// Returns what was freed since the last call. Others may get these places from now on.
    /// Nothing of the frame may be recorded yet, as the buffer may change.
    pub fn begin_frame(&mut self, gpu: &Gpu) -> Vec<Range<u32>> {
        let freed = std::mem::take(&mut self.freed);
        for range in &freed {
            self.ranges.free(range.clone());
            self.written_by_gpu.retain(|written| written != range);
        }
        let capacity = Self::capacity(&self.buffer);
        let is_nearly_full = self.ranges.used_end() > capacity - capacity / 8;
        let growth = self.growth.take().or_else(|| {
            let can_grow = capacity < Self::largest_capacity(gpu);
            (is_nearly_full && can_grow).then(|| self.start_growth(gpu, 0))
        });
        if let Some(growth) = growth {
            self.grow(gpu, growth, Self::MOVED_BYTES_PER_FRAME);
        }
        freed
    }
}

#[cfg(test)]
mod tests {
    use plana_rhi::{GpuConfig, ShaderCompiler, can_tests_draw, find_shader_compiler};

    use super::*;

    fn open_gpu() -> Option<Gpu> {
        let shaders = can_tests_draw().then(|| ShaderCompiler {
            program: find_shader_compiler().unwrap(),
            shader_folder: "shaders".into(),
            cache_folder: std::env::temp_dir().join("plana_arena_tests"),
        })?;
        let config = GpuConfig {
            validation: true,
            shaders: shaders.into(),
            pipeline_cache_file: None,
        };
        Some(Gpu::open(config).unwrap())
    }

    #[test]
    fn what_comes_into_the_room_that_was_left_moves_nothing() {
        let Some(gpu) = open_gpu() else {
            return;
        };
        let mut arena = Arena::<u32>::new(&gpu, "test", wgpu::BufferUsages::empty(), 1000);
        let first = arena.upload(&gpu, &[3; 900]).unwrap();
        arena.leave_room(&gpu, 2.5);
        let roomy = arena.buffer.clone();
        let fill = arena.fill(&gpu);
        assert_eq!((fill.used_bytes, fill.gap_bytes), (3600, 0));
        assert_eq!((fill.name, fill.size_bytes), ("test", 9000));
        assert!(fill.limit_bytes > 100 << 20);
        assert_eq!(roomy.size(), 2250 * 4);
        for _ in 0..10 {
            arena.begin_frame(&gpu);
            arena.upload(&gpu, &[4; 100]).unwrap();
        }
        assert_eq!(arena.buffer, roomy);
        let bytes = gpu.read_buffer(&arena.buffer).unwrap();
        let all: &[u32] = bytemuck::cast_slice(&bytes);
        assert_eq!(all[first.start as usize..first.end as usize], [3; 900]);

        arena.free(first);
        arena.begin_frame(&gpu);
        let fill = arena.fill(&gpu);
        assert_eq!((fill.used_bytes, fill.gap_bytes), (4000, 3600));
        gpu.check().unwrap();
    }

    #[test]
    fn a_nearly_full_buffer_moves_in_pieces_and_loses_nothing_that_is_written_meanwhile() {
        const CAPACITY: u32 = 10 << 20;
        let Some(gpu) = open_gpu() else {
            return;
        };
        let mut arena = Arena::<u32>::new(&gpu, "test", wgpu::BufferUsages::empty(), CAPACITY);
        let start_size = arena.buffer.size();
        // Shaders are played by writes to the buffer that is current.
        let shader_writes = |arena: &Arena<u32>, place: &Range<u32>, value: u32| {
            let values = vec![value; place.len()];
            let offset = u64::from(place.start) * 4;
            gpu.queue
                .write_buffer(&arena.buffer, offset, bytemuck::cast_slice(&values));
        };
        let by_shaders = arena.allocate(&gpu, 100).unwrap();
        shader_writes(&arena, &by_shaders, 1);
        let gone = arena.upload(&gpu, &[2; 100]).unwrap();
        let many: Vec<u32> = (0..CAPACITY - 1000).collect();
        let many_at = arena.upload(&gpu, &many).unwrap();
        arena.free(gone.clone());

        let mut frames = 0;
        let mut expected = vec![(many_at, many)];
        while arena.buffer.size() == start_size {
            arena.begin_frame(&gpu);
            shader_writes(&arena, &by_shaders, 10 + frames);
            let values = vec![20 + frames; 50];
            expected.push((arena.upload(&gpu, &values).unwrap(), values));
            frames += 1;
        }
        assert_eq!(expected[1].0.start, gone.start);
        assert_eq!(frames, 3, "40 MB in pieces of 16 MB");
        expected.push((by_shaders, vec![12; 100]));

        // More than what is left: at once.
        let larger = vec![7; CAPACITY as usize];
        expected.push((arena.upload(&gpu, &larger).unwrap(), larger));
        let bytes = gpu.read_buffer(&arena.buffer).unwrap();
        let all: &[u32] = bytemuck::cast_slice(&bytes);
        for (place, values) in expected {
            let is_there = all[place.start as usize..place.end as usize] == values;
            assert!(is_there, "{place:?}");
        }
        gpu.check().unwrap();
    }
}
