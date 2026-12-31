//! The allocator of the whole program: that of the system, which remembers for about one of every `BYTES_PER_SAMPLE`
//! where it was asked for, while there is a `Measuring`. What was sampled is followed until it is freed.

#![allow(unsafe_code)]

use std::alloc::{GlobalAlloc, Layout, System};
use std::cell::Cell;
use std::sync::atomic::{AtomicU8, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, PoisonError};

use rustc_hash::FxHashMap;

use crate::measuring::Measuring;

/// A sample takes some microseconds, and a rewind record copies tens of megabytes in a frame.
const BYTES_PER_SAMPLE: f64 = 2.0 * 1024.0 * 1024.0;
const MOST_FRAMES: usize = 64;
/// One line of the processor's cache.
const BUCKET: usize = 8;
const BUCKETS: usize = 2048;

/// The return addresses, the innermost first.
pub(crate) type Stack = Arc<[usize]>;

/// The memory that is sampled now, so that freeing the rest takes only a look into one bucket.
static SAMPLED: [AtomicUsize; BUCKET * BUCKETS] = [const { AtomicUsize::new(0) }; BUCKET * BUCKETS];
/// How many of each bucket are in use. Small enough to stay in the nearest cache of the processor.
static USED: [AtomicU8; BUCKETS] = [const { AtomicU8::new(0) }; BUCKETS];
static HELD: Mutex<Option<Held>> = Mutex::new(None);

thread_local! {
    static BYTES_LEFT: Cell<usize> = const { Cell::new(0) };
    static RANDOM: Cell<u64> = const { Cell::new(0) };
    /// While this module itself asks for memory.
    static IS_SAMPLING: Cell<bool> = const { Cell::new(false) };
}

#[derive(Clone, Copy, Default)]
struct HeldStack {
    bytes: f64,
    samples: u32,
}

#[derive(Default)]
struct Held {
    stacks: FxHashMap<Stack, HeldStack>,
    /// By the place in `SAMPLED`: who asked for it, and for how many bytes it stands.
    samples: FxHashMap<usize, (Stack, f64)>,
}

/// All that is held now, by where it was asked for. The bytes are an estimate: the more of them, the better.
pub(crate) fn list_held() -> Vec<(Stack, f64)> {
    let list = |held: &mut Held| {
        let stacks = held.stacks.iter();
        stacks
            .map(|(stack, held)| (stack.clone(), held.bytes))
            .collect()
    };
    without_sampling(|| with_held(list)).unwrap_or_default()
}

/// `None` when this thread is already in here.
fn without_sampling<R>(act: impl FnOnce() -> R) -> Option<R> {
    let was = IS_SAMPLING.try_with(|it| it.replace(true)).unwrap_or(true);
    if was {
        return None;
    }
    let done = act();
    _ = IS_SAMPLING.try_with(|it| it.set(false));
    Some(done)
}

fn with_held<R>(act: impl FnOnce(&mut Held) -> R) -> R {
    let mut held = HELD.lock().unwrap_or_else(PoisonError::into_inner);
    act(held.get_or_insert_default())
}

fn bucket_of(address: usize) -> usize {
    // The lowest bits are 0 in every address, and the highest of the product are the best mixed.
    let mixed = (address as u64 >> 4).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    (mixed >> (64 - BUCKETS.ilog2())) as usize
}

fn find_in_bucket(address: usize, wanted: usize) -> Option<usize> {
    let start = bucket_of(address) * BUCKET;
    let slots = SAMPLED[start..start + BUCKET].iter();
    let mut slots = slots.map(|slot| slot.load(Ordering::Relaxed));
    slots.position(|slot| slot == wanted).map(|at| start + at)
}

/// How far to the next sample, so that every byte has the same chance whatever the program does in turns.
fn next_distance() -> f64 {
    let random = RANDOM.try_with(|random| {
        let mut bits = random.get();
        if bits == 0 {
            // Every thread has its own address for it.
            bits = std::ptr::from_ref(random) as u64 | 1;
        }
        bits ^= bits << 13;
        bits ^= bits >> 7;
        bits ^= bits << 17;
        random.set(bits);
        bits
    });
    let part = ((random.unwrap_or(1) >> 11) as f64 + 1.0) / (1_u64 << 53) as f64;
    -part.ln() * BYTES_PER_SAMPLE
}

fn count_new(memory: *mut u8, size: usize) {
    if !Measuring::is_on() {
        return;
    }
    let is_sampled = BYTES_LEFT.try_with(|left| {
        let rest = left.get().checked_sub(size);
        left.set(rest.unwrap_or(0));
        rest.is_none()
    });
    if is_sampled == Ok(true) && !memory.is_null() {
        add_sample(memory as usize, size);
    }
}

#[cold]
#[inline(never)]
fn add_sample(address: usize, size: usize) {
    without_sampling(|| {
        _ = BYTES_LEFT.try_with(|left| left.set(next_distance() as usize));
        let mut frames = [0; MOST_FRAMES];
        let mut count = 0;
        // SAFETY: walks only the stack of this thread. What it does without a lock is finding names, which it is not
        // asked for.
        unsafe {
            backtrace::trace_unsynchronized(|frame| {
                frames[count] = frame.ip() as usize;
                count += 1;
                count < MOST_FRAMES
            });
        }
        // Small ones are met seldom and stand for many like them.
        let size = size as f64;
        let bytes = size / -(-size / BYTES_PER_SAMPLE).exp_m1();
        with_held(|held| {
            // With a full bucket it is as if it had not been met.
            let Some(slot) = find_in_bucket(address, 0) else {
                return;
            };
            let known = held.stacks.get_key_value(&frames[..count]);
            let stack = known.map_or_else(|| frames[..count].into(), |(stack, _)| stack.clone());
            let of_stack = held.stacks.entry(stack.clone()).or_default();
            of_stack.bytes += bytes;
            of_stack.samples += 1;
            held.samples.insert(slot, (stack, bytes));
            SAMPLED[slot].store(address, Ordering::Relaxed);
            USED[slot / BUCKET].fetch_add(1, Ordering::Relaxed);
        });
    });
}

fn count_freed(memory: *mut u8) {
    let address = memory as usize;
    let is_used = USED[bucket_of(address)].load(Ordering::Relaxed) > 0;
    if is_used && find_in_bucket(address, address).is_some() {
        remove_sample(address);
    }
}

#[cold]
#[inline(never)]
fn remove_sample(address: usize) {
    without_sampling(|| {
        with_held(|held| {
            let Some(slot) = find_in_bucket(address, address) else {
                return;
            };
            SAMPLED[slot].store(0, Ordering::Relaxed);
            USED[slot / BUCKET].fetch_sub(1, Ordering::Relaxed);
            let Some((stack, bytes)) = held.samples.remove(&slot) else {
                return;
            };
            if let Some(of_stack) = held.stacks.get_mut(&stack) {
                of_stack.bytes -= bytes;
                of_stack.samples -= 1;
                if of_stack.samples == 0 {
                    held.stacks.remove(&stack);
                }
            }
        });
    });
}

struct SampledHeap;

#[global_allocator]
static HEAP: SampledHeap = SampledHeap;

// SAFETY: every call goes on to the allocator of the system unchanged. What is counted beside it never touches the
// memory itself, and asks for its own memory without being counted.
unsafe impl GlobalAlloc for SampledHeap {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let memory = unsafe { System.alloc(layout) };
        count_new(memory, layout.size());
        memory
    }
    unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
        let memory = unsafe { System.alloc_zeroed(layout) };
        count_new(memory, layout.size());
        memory
    }
    unsafe fn dealloc(&self, memory: *mut u8, layout: Layout) {
        // Before another thread can get the same address.
        count_freed(memory);
        unsafe { System.dealloc(memory, layout) };
    }
    unsafe fn realloc(&self, memory: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        count_freed(memory);
        let moved = unsafe { System.realloc(memory, layout, new_size) };
        count_new(moved, new_size);
        moved
    }
}
