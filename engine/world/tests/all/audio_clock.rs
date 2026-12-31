use plana_world::audio_clock::AudioClock;

#[test]
fn the_audio_clock_covers_whole_ticks_and_carries_fractions() {
    let mut clock = AudioClock::default();
    assert!((0..14_400).all(|_| clock.take_tick_frames(1.0 / 60.0) == 800));
    let mut odd = AudioClock::default();
    let frames: Vec<_> = (0..1440)
        .map(|_| odd.take_tick_frames(1.0 / 144.0))
        .collect();
    assert!(frames.iter().all(|frames| [333, 334].contains(frames)));
    assert_eq!(frames.iter().sum::<u64>(), 480_000);
    assert_eq!(odd.take_tick_frames(0.0), 0);
}
