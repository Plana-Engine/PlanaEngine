//! The water level.

use crate::Level;

#[test]
fn the_stream_carries_the_driftwood_away_and_the_stone_sinks() {
    let mut level = Level::start("water");
    let place = |level: &Level, name| level.position(level.named(name));
    let rapids_start = place(&level, "LogRapids");
    let stream_start = place(&level, "LogStream");
    level.ticks(600);
    // How far they get differs, because a log can catch on a stone.
    assert!(place(&level, "LogRapids").z < rapids_start.z - 1.0);
    assert!(place(&level, "LogStream").z < stream_start.z - 1.0);
    assert!(place(&level, "LogPool").y.abs() < 0.1);
    assert!(place(&level, "RiverStone").y < -0.3);
}
