use std::time::{Duration, Instant};

use log::{error, info, warn};
use plana_core::error::{Result, ResultContext};
use plana_core::input::InputFrame;
use plana_core::reflect::NamedEnum;
use plana_core::sections;
use plana_gameplay::game_state::GameState;
use plana_world::system::{Stage, SystemStage};
use plana_world::time::FrameTime;

use super::{Runtime, SceneStage};
use crate::config::{GameQuit, HeadlessClock};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameEnd {
    Continue,
    Quit,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameClock {
    Configured,
    /// The caller needs to inspect each tick, regardless of the display rate.
    OneTick,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct FrameStats {
    pub frames: u64,
    pub last_frame_ticks: u32,
    /// Content files that changed and were read again.
    pub files_reloaded: u64,
    /// Game time given up because the simulation could not keep up.
    pub dropped_sec: f64,
    pub frames_with_dropped_time: u64,
}

/// A frame that has its input and has not played yet.
pub struct StartedFrame {
    /// All that the devices did, also what the game will not get.
    pub devices: InputFrame,
    span: FrameSpan,
    /// The last picture stays, or the loading screen shows.
    holds_picture: bool,
    /// It plays and is not drawn.
    skips_picture: bool,
}
impl StartedFrame {
    /// Nobody looks at this frame, so it only plays. It is drawn all the same where a person or a recording may look.
    pub fn skip_picture(&mut self) {
        self.skips_picture = true;
    }
    pub fn delta_sec(&self) -> f64 {
        self.span.sec
    }
}

/// The time of a frame, before the play speed.
#[derive(Clone, Copy)]
pub(super) struct FrameSpan {
    pub sec: f64,
    pub deterministic: bool,
}

/// How a frame's time becomes the time of its ticks.
#[derive(Clone, Copy)]
pub(super) struct TickPace {
    /// More ticks per frame.
    pub fast_forward: f64,
    /// Shorter ticks.
    pub slow_motion: f64,
}

struct TicksRun {
    alpha: f64,
    game_sec: f64,
}

impl Runtime {
    pub fn step_frame(&mut self) -> Result<FrameEnd> {
        let Some(mut frame) = self.start_frame() else {
            return Ok(FrameEnd::Quit);
        };
        self.play_frame(&mut frame)?;
        self.finish_frame(&frame)
    }

    /// Returns how many frames ran before the program was asked to quit.
    pub fn step_frames(&mut self, count: u64) -> Result<u64> {
        for frame in 0..count {
            if self.step_frame()? == FrameEnd::Quit {
                return Ok(frame);
            }
        }
        Ok(count)
    }

    /// Until the program is asked to quit.
    pub fn run(&mut self) -> Result<()> {
        while self.step_frame()? == FrameEnd::Continue {}
        Ok(())
    }

    /// The first of the three parts of `step_frame`, for a tool that works between them. `None` when the program is
    /// to quit.
    pub fn start_frame(&mut self) -> Option<StartedFrame> {
        self.start_frame_with_clock(FrameClock::Configured)
    }

    pub fn start_frame_with_clock(&mut self, clock: FrameClock) -> Option<StartedFrame> {
        if self.platform.should_quit() {
            return None;
        }
        self.measure_what_is_asked();
        self.times.start_frame(self.measuring.is_some());
        self.wait_for_screen();
        let span = self.advance_clock(clock);
        sections::time("runtime.changed_files", || self.take_in_changed_files());
        sections::time("runtime.far_meshes", || self.take_in_far_meshes());
        let tick = self.simulation.tick;
        let devices = sections::time("runtime.poll_events", || {
            self.platform.poll_events(tick, span.sec as f32)
        });
        if devices.quit_requested {
            return None;
        }
        if self.is_minimized() {
            std::thread::sleep(Duration::from_millis(8));
        }
        let has_focus = self.platform.has_window_focus();
        if has_focus && !std::mem::replace(&mut self.had_focus, has_focus) {
            // A person who plugs headphones in comes back to the window after that.
            self.open_speaker_again();
        }
        self.had_focus = has_focus;
        Some(StartedFrame {
            devices,
            span,
            holds_picture: false,
            skips_picture: false,
        })
    }

    /// Runs the ticks of the frame and what moves in every frame.
    pub fn play_frame(&mut self, frame: &mut StartedFrame) -> Result<()> {
        let played = self.play_ticks_and_stages(frame);
        self.report_failed_frame(played)
    }
    fn report_failed_frame(&self, done: Result<()>) -> Result<()> {
        done.inspect_err(|error| {
            let (frame, tick) = (self.stats.frames, self.simulation.tick);
            error!("Frame {frame} (tick {tick}) failed: {}", error.message);
        })
    }

    fn play_ticks_and_stages(&mut self, frame: &mut StartedFrame) -> Result<()> {
        let span = frame.span;
        self.world.apply_commands();
        self.end_preview_before_play();
        let mut input = self.read_frame_input(&frame.devices, span);
        self.times.lap(SystemStage::Input);

        self.receive_multiplayer(span.sec);
        let ticks = self.run_ticks(&mut input, span);
        self.send_multiplayer();
        let ticks = ticks?;
        frame.skips_picture &= self.can_skip_picture();
        self.world.set_resource(FrameTime {
            frame: self.next_picture(),
            delta_sec: span.sec,
            game_delta_sec: ticks.game_sec,
            interpolation_alpha: ticks.alpha,
            latest_tick: self.simulation.tick,
            scene_started: self.played_time().scene_started,
        });
        frame.holds_picture = self.holds_picture(span)?;
        if !frame.holds_picture {
            self.close_loading_screen();
            self.put_input_into_drawn_camera(&input, span, ticks.alpha);
            if !frame.skips_picture {
                sections::time("runtime.request_picture", || self.request_drawn_frame(span));
            }
            self.run_stages(|stage| !stage.rules().on_fixed_tick)?;
            self.place_viewer_camera();
        }
        Ok(())
    }

    /// Shows what the frame played.
    pub fn finish_frame(&mut self, frame: &StartedFrame) -> Result<FrameEnd> {
        let shown = self.show_frame(frame);
        self.report_failed_frame(shown)?;
        if frame.skips_picture {
            self.skipped_pictures += 1;
        } else {
            self.note_frame_time();
        }
        self.stats.frames += 1;
        self.systems.end_timing_frame();
        if std::mem::take(&mut self.game_quits) {
            self.quit_game();
        }
        Ok(if self.platform.should_quit() {
            FrameEnd::Quit
        } else {
            FrameEnd::Continue
        })
    }

    fn show_frame(&mut self, frame: &StartedFrame) -> Result<()> {
        let span = frame.span;
        if frame.holds_picture {
            return self.run_loading_frame(span);
        }
        sections::time("runtime.update_ui", || self.update_ui(span.sec));
        self.times.lap(SystemStage::Extract);
        self.draw_frame(span)?;
        self.times.lap(SystemStage::Render);
        self.note_picture_shown(span);
        Ok(())
    }

    fn note_frame_time(&mut self) {
        self.times.end_frame(
            self.stats.frames + 1,
            self.stats.last_frame_ticks,
            self.long_frame_ms(),
            self.systems.timings(),
        );
    }

    /// The frames of one picture have the same number, so that it shows what the particles did in all of them.
    fn next_picture(&self) -> u64 {
        self.stats.frames - self.skipped_pictures
    }

    /// The first picture of a scene also ends its loading.
    fn can_skip_picture(&self) -> bool {
        self.has_graphics()
            && !self.config.has_window()
            && self.frame_recording.is_none()
            && self.scene_load_progress().stage == SceneStage::Shown
    }

    /// Nothing is drawn meanwhile.
    pub fn is_minimized(&self) -> bool {
        self.config.has_window()
            && (self.platform.window_width() == 0 || self.platform.window_height() == 0)
    }

    fn advance_clock(&mut self, clock: FrameClock) -> FrameSpan {
        let now = Instant::now();
        let measured = now.duration_since(std::mem::replace(&mut self.pace.last_frame, now));
        if clock == FrameClock::OneTick {
            return FrameSpan {
                sec: self.config.tick_sec(),
                deterministic: true,
            };
        }
        if let Some(recording) = &mut self.frame_recording {
            if self.config.has_window() {
                recording.wait_for_next_frame();
            }
            return FrameSpan {
                sec: recording.frame_sec,
                deterministic: true,
            };
        }
        match self.config.fixed_frame_sec() {
            Some(sec) => {
                if let Some(game) = &mut self.multiplayer {
                    game.wait_for_next_frame(sec);
                }
                FrameSpan {
                    sec,
                    deterministic: true,
                }
            }
            None => FrameSpan {
                sec: self
                    .pace
                    .pacer
                    .advance(measured.as_secs_f64() * self.speaker_pace()),
                deterministic: false,
            },
        }
    }

    pub(super) fn run_stages(&mut self, runs: impl Fn(SystemStage) -> bool) -> Result<()> {
        for &(name, stage) in SystemStage::ALL {
            if runs(stage) {
                self.systems
                    .run_stage(stage, &mut self.world)
                    .context(format!("stage {name} did not run"))?;
                self.times.lap(stage);
            }
        }
        Ok(())
    }

    fn run_ticks(&mut self, input: &mut InputFrame, span: FrameSpan) -> Result<TicksRun> {
        self.stats.last_frame_ticks = 0;
        if self.holds_ticks(span) {
            return Ok(TicksRun {
                alpha: 1.0,
                game_sec: 0.0,
            });
        }
        let speed = self.simulation.play_speed;
        let pace = TickPace {
            fast_forward: match self.replay.running() {
                _ if span.deterministic => 1.0,
                Some(_) => speed,
                None => speed.max(1.0),
            },
            slow_motion: speed.min(1.0),
        };
        let steps = self.pace.stepper.advance(span.sec * pace.fast_forward);
        self.note_dropped_time(steps.dropped_sec);
        let replaying = self.replay.running().is_some();
        let catching_up = self.replay.is_catching_up();
        let mut game_sec = 0.0;
        let mut last_tick_sec = 0.0;
        let tick_count = self.ticks_this_frame(steps.ticks);
        for tick in 0..tick_count {
            if catching_up && tick > 0 {
                self.run_undrawn_frame_update(last_tick_sec)?;
            }
            let start = Instant::now();
            last_tick_sec = self.run_tick(input, span, pace, tick == 0)?;
            self.stats.last_frame_ticks += 1;
            self.times.note_tick(start);
            game_sec += last_tick_sec;
            // After the last one the next frame asks, which mostly has no tick of its own.
            if tick + 1 < tick_count && self.holds_ticks(span) {
                break;
            }
        }
        self.finish_replay_if_done();

        let in_pause = self.is_in_any_pause();
        Ok(TicksRun {
            alpha: if replaying
                || (in_pause && !self.is_preview_playing())
                || self.draws_whole_ticks(span)
            {
                1.0
            } else {
                steps.alpha
            },
            game_sec: if catching_up {
                last_tick_sec
            } else if replaying || in_pause {
                game_sec
            } else {
                span.sec * pace.fast_forward * pace.slow_motion
            },
        })
    }

    fn draws_whole_ticks(&self, span: FrameSpan) -> bool {
        span.deterministic && self.config.headless_clock == HeadlessClock::OneTickPerFrame
    }

    fn ticks_this_frame(&self, clock_ticks: u32) -> u32 {
        let is_paused = self.simulation.paused;
        if is_paused && self.simulation.pending_steps > 0 {
            // One a frame, whatever the clock says: a frame of input reaches exactly one tick.
            return 1;
        }
        match self.replay.running() {
            Some(_) if is_paused => 0,
            Some(running) => running.ticks_this_frame(clock_ticks),
            None => clock_ticks,
        }
    }

    /// A replay that catches up draws one frame for many ticks. What moves per frame still takes every tick.
    pub(super) fn run_undrawn_frame_update(&mut self, tick_sec: f64) -> Result<()> {
        self.world.set_resource(FrameTime {
            frame: self.next_picture(),
            delta_sec: tick_sec,
            game_delta_sec: tick_sec,
            latest_tick: self.simulation.tick,
            scene_started: self.played_time().scene_started,
            ..FrameTime::default()
        });
        self.run_stages(|stage| stage == SystemStage::FrameUpdate)
    }

    fn note_dropped_time(&mut self, dropped_sec: f64) {
        if dropped_sec <= 0.0 || self.simulation.paused {
            return;
        }
        if self.stats.frames_with_dropped_time == 0 {
            warn!(
                "Simulation fell behind: a frame owed more than {} fixed ticks, so {:.1} ms of game time was dropped \
                 and the game plays slower than real time while this lasts (logged once)",
                self.config.max_ticks_per_frame,
                dropped_sec * 1000.0
            );
        }
        self.stats.dropped_sec += dropped_sec;
        self.stats.frames_with_dropped_time += 1;
    }

    pub fn is_paused_by_game(&self) -> bool {
        GameState::is_stopped(&self.world)
    }
    pub(super) fn is_in_any_pause(&self) -> bool {
        self.simulation.paused || self.is_paused_by_game()
    }

    fn quit_game(&mut self) {
        match self.config.game_quit {
            GameQuit::Program => self.platform.request_quit(),
            GameQuit::Play => match self.stop_play() {
                Ok(_) => info!("The game quit; the scene is as it was before the play"),
                Err(error) => error!("GameQuitRequest failed: {}", error.message),
            },
        }
    }
}
