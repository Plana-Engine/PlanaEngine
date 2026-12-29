//! The tests of `plana_net` as one program, which links faster than one for each file.

mod connections;
mod damaged_packets;
mod late_joiner;
mod replication;
mod session;
mod udp;

use plana_core::random::RandomStream;
use plana_net::loopback::LoopbackOptions;

const TICK_SEC: f64 = 1.0 / 60.0;

fn bad_line(seed: u64) -> LoopbackOptions {
    LoopbackOptions {
        latency_sec: 0.05,
        jitter_sec: 0.05,
        loss_rate: 0.12,
        duplicate_rate: 0.05,
        seed,
    }
}

fn random_bytes(count: usize, seed: u64) -> Vec<u8> {
    let mut random = RandomStream::new(seed);
    (0..count).map(|_| random.next_u64() as u8).collect()
}
