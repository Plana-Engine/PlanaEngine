use std::cell::RefCell;
use std::collections::VecDeque;
use std::rc::Rc;

use plana_audio::{
    AudioDevice, AudioEngine, Frame, MIN_TARGET_BUFFERED_FRAMES, Pacer, target_buffered_frames,
};
use plana_core::error::{Error, Result};
use plana_core::pacing::FixedStepper;

use crate::support::{SAMPLE_RATE_HZ, TICK_FRAMES, is_silent, mix_ticks, open, signal};

const CAPACITY_FRAMES: u32 = 9600;

/// A device whose clock the test turns.
#[derive(Clone, Default)]
struct TestDevice {
    queued: Rc<RefCell<VecDeque<Frame>>>,
    is_broken: Rc<RefCell<bool>>,
    is_headphones: Rc<RefCell<bool>>,
}

impl TestDevice {
    /// What is heard while `count` frames pass; it is shorter when the device runs out.
    fn play(&self, count: usize) -> Vec<Frame> {
        let mut queued = self.queued.borrow_mut();
        let count = count.min(queued.len());
        queued.drain(..count).collect()
    }
}

impl AudioDevice for TestDevice {
    fn queued_frames(&self) -> u64 {
        self.queued.borrow().len() as u64
    }
    fn queue(&mut self, frames: &[Frame]) -> Result<()> {
        if *self.is_broken.borrow() {
            return Err(Error::invalid("unplugged"));
        }
        self.queued.borrow_mut().extend(frames);
        Ok(())
    }
    fn is_headphones(&self) -> bool {
        *self.is_headphones.borrow()
    }
}

fn engine_with_device(capacity_frames: u32, prefill_frames: u32) -> (AudioEngine, TestDevice) {
    let mut engine = AudioEngine::new(None);
    let device = TestDevice::default();
    engine
        .start_output(Box::new(device.clone()), capacity_frames, prefill_frames)
        .unwrap();
    (engine, device)
}

#[test]
fn the_device_gets_the_mixed_frames_in_order_and_no_more_than_fit() {
    let (mut engine, device) = engine_with_device(2000, 100);
    let stream = open(&mut engine, &signal(4000));
    engine.play(stream, 0);
    let mixed = mix_ticks(&mut engine, 2);
    assert_eq!(engine.buffered_output_frames(), Some(1700));
    let last = engine.mix(TICK_FRAMES)[..300].to_vec();
    assert_eq!(engine.buffered_output_frames(), Some(2000));

    let heard = device.play(2400);
    assert!(is_silent(&heard[..100]));
    assert_eq!(heard[100..], [mixed, last].concat());
    engine.mix(10);
    let shown = engine.inspect()["output"].clone();
    assert_eq!(shown["played_frames"].as_u64(), Some(2000));
    assert_eq!(shown["overflow_frames"].as_u64(), Some(500));
    assert_eq!(shown["underruns"].as_u64(), Some(1));
}

#[test]
fn a_suspended_output_queues_nothing_and_resumes_at_the_target_latency() {
    let (mut engine, device) = engine_with_device(CAPACITY_FRAMES, 0);
    engine.mix(TICK_FRAMES);
    engine.suspend_output();
    mix_ticks(&mut engine, 5);
    assert_eq!(engine.clock_frames(), 6 * u64::from(TICK_FRAMES));
    assert_eq!(engine.buffered_output_frames(), None);
    assert_eq!(device.play(CAPACITY_FRAMES as usize).len(), 800);

    engine.resume_output(2400);
    assert_eq!(engine.buffered_output_frames(), Some(2400));
    engine.mix(TICK_FRAMES);
    engine.suspend_output();
    engine.resume_output(2400);
    assert_eq!(engine.buffered_output_frames(), Some(3200));
    let shown = engine.inspect()["output"].clone();
    assert_eq!(shown["suspended"].as_bool(), Some(false));
    assert_eq!(shown["refill_frames"].as_u64(), Some(2400));
    assert_eq!(shown["overflow_frames"].as_u64(), Some(0));
}

#[test]
fn a_device_that_fails_is_let_go() {
    let (mut engine, device) = engine_with_device(CAPACITY_FRAMES, 0);
    *device.is_broken.borrow_mut() = true;
    engine.mix(TICK_FRAMES);
    assert_eq!(engine.buffered_output_frames(), None);
    assert!(engine.inspect()["output"].is_null());
}

#[test]
fn the_pace_steers_the_waiting_sound_toward_its_target() {
    let pacer = Pacer::default();
    let target = u64::from(pacer.target_buffered_frames);
    assert_eq!(pacer.scale(target), 1.0);
    assert!((1.0 + 1.0e-9..=1.0 + Pacer::MAX_ADJUST).contains(&pacer.scale(0)));
    assert!(pacer.scale(target * 4) < 1.0);
    assert!(pacer.scale(1_000_000) >= 1.0 - Pacer::MAX_ADJUST);

    let tick = u64::from(TICK_FRAMES);
    let relaxed = Pacer {
        dead_zone_frames: TICK_FRAMES,
        ..pacer
    };
    assert_eq!(relaxed.scale(target - tick), 1.0);
    assert_eq!(relaxed.scale(target + tick), 1.0);
    assert!((1.0 + 1.0e-9..1.001).contains(&relaxed.scale(target - tick - 24)));
}

#[test]
fn three_ticks_wait_for_the_device_at_slow_tick_rates_and_50_ms_at_fast_ones() {
    for (hz, frames) in [(60.0, 2400), (30.0, 4800), (20.0, 7200), (120.0, 2400)] {
        assert_eq!(target_buffered_frames(1.0 / hz), frames);
    }
    assert_eq!(target_buffered_frames(0.0), MIN_TARGET_BUFFERED_FRAMES);
}

struct PacingRun {
    ran_out: bool,
    /// The lowest and the highest mean of a second, after the first ten.
    mean_buffered: [f64; 2],
}

/// Four minutes of frames of uneven length, with a device whose clock is off by `drift`.
fn run_window(drift: f64, is_paced: bool) -> PacingRun {
    const DEVICE_PERIOD_FRAMES: usize = 480;
    let pacer = Pacer::default();
    let (mut engine, device) = engine_with_device(CAPACITY_FRAMES, pacer.target_buffered_frames);
    let mut stepper = FixedStepper::new(1.0 / 60.0, 8);
    let mut run = PacingRun {
        ran_out: false,
        mean_buffered: [f64::MAX, 0.0],
    };
    let (mut wall_sec, mut owed_frames) = (0.0, 0.0);
    let mut second = (1.0, 0.0, 0.0);
    let mut random = 12345_u32;
    while wall_sec < 240.0 {
        random = random.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        let jitter = f64::from(random >> 8) / f64::from(1 << 24) - 0.5;
        let frame_sec = 1.0 / 60.0 + jitter * 0.004;
        let buffered = engine.buffered_output_frames().unwrap();
        let scale = if is_paced { pacer.scale(buffered) } else { 1.0 };
        for _ in 0..stepper.advance(frame_sec * scale).ticks {
            engine.mix(TICK_FRAMES);
        }
        owed_frames += frame_sec * SAMPLE_RATE_HZ * (1.0 + drift);
        while owed_frames >= DEVICE_PERIOD_FRAMES as f64 {
            owed_frames -= DEVICE_PERIOD_FRAMES as f64;
            run.ran_out |= device.play(DEVICE_PERIOD_FRAMES).len() < DEVICE_PERIOD_FRAMES;
            second.1 += device.queued_frames() as f64;
            second.2 += 1.0;
        }
        wall_sec += frame_sec;
        if wall_sec >= second.0 {
            let mean = second.1 / second.2;
            if wall_sec >= 10.0 {
                let [low, high] = run.mean_buffered;
                run.mean_buffered = [low.min(mean), high.max(mean)];
            }
            second = (second.0 + 1.0, 0.0, 0.0);
        }
    }
    let shown = engine.inspect()["output"].clone();
    assert_eq!(shown["overflow_frames"].as_u64(), Some(0));
    run
}

#[test]
fn the_ticks_follow_the_clock_of_the_device_for_minutes() {
    let target = f64::from(Pacer::default().target_buffered_frames);
    let tick = f64::from(TICK_FRAMES);
    for drift in [-0.005, 0.0, 0.005] {
        let run = run_window(drift, true);
        let [low, high] = run.mean_buffered;
        assert!(!run.ran_out);
        assert!(
            low >= target - tick && high <= target + tick,
            "drift {drift}: {low}..{high}"
        );
    }
    assert!(run_window(0.005, false).ran_out);
}

#[test]
fn headphones_are_known_as_soon_as_the_sound_goes_to_them() {
    let mut engine = AudioEngine::new(None);
    assert!(!engine.plays_on_headphones());
    let device = TestDevice::default();
    engine
        .start_output(Box::new(device.clone()), CAPACITY_FRAMES, 0)
        .unwrap();
    assert!(!engine.plays_on_headphones());
    *device.is_headphones.borrow_mut() = true;
    assert!(engine.plays_on_headphones());
}
