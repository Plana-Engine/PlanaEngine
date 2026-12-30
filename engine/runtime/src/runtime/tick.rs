use log::{info, warn};
use plana_core::error::Result;
use plana_core::input::InputFrame;
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::{GameQuitRequest, SceneLoadRequest};
use plana_gameplay::player::{LocalPlayersRequest, PlayerInputs};
use plana_gameplay::save_game::{DeleteSaveRequest, LoadGameRequest, SaveGameRequest};
use plana_gameplay::scene_loading::SceneReadyMessage;
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest};
use plana_world::system::Stage;
use plana_world::time::{FixedTime, PlayedTime, TimePause};

use super::Runtime;
use super::frame::{FrameSpan, TickPace};

const SCENE_READY_IN_TICK: u32 = 2;

/// What the systems of a tick asked the runtime for, which it does between ticks.
#[derive(Default)]
pub(super) struct TickEndRequests {
    pub deletes: Vec<StringId>,
    pub save: Option<StringId>,
    pub load: Option<StringId>,
    pub scene: Option<SceneLoadRequest>,
    pub local_players: Option<u32>,
    pub closed_screens: Vec<CloseScreenRequest>,
    pub opened_screens: Vec<OpenScreenRequest>,
}

impl Runtime {
    /// Returns how much game time passed.
    pub(super) fn run_tick(
        &mut self,
        frame: &mut InputFrame,
        span: FrameSpan,
        pace: TickPace,
        is_first_of_frame: bool,
    ) -> Result<f64> {
        let steps_in_pause = self.simulation.paused && self.simulation.pending_steps > 0;
        self.simulation.pending_steps -= u32::from(steps_in_pause);
        let held_by_tools = self.simulation.paused && !steps_in_pause;
        let tick_sec = self.config.tick_sec();
        let live_sec = if held_by_tools {
            0.0
        } else {
            tick_sec * pace.slow_motion
        };

        self.begin_first_tick();
        self.begin_multiplayer_tick();
        let mut inputs = self.read_player_inputs(frame, span, is_first_of_frame);
        let catching_up = self.replay.is_catching_up();
        let played_sec = self.replay_next_tick(&mut inputs).unwrap_or(live_sec);
        let time_passes = played_sec > 0.0;
        let scene_started = self.played_time().scene_started;
        if !scene_started {
            self.drop_navigation_of_edited_scene(time_passes);
        }
        if time_passes && !scene_started {
            self.join_local_players(0);
        }
        if time_passes {
            self.start_play_if_waiting();
            sections::time("streaming.follow_viewers", || self.stream_level());
            self.played_time_mut().scene_started = true;
        }
        sections::time("replay.record_tick", || {
            self.record_tick(&inputs, played_sec);
        });
        let paused_by_game = time_passes && self.is_paused_by_game();
        let delta_sec = if paused_by_game { 0.0 } else { played_sec };

        #[cfg(debug_assertions)]
        if let Err(errors) = self.world.recheck_rules() {
            panic!("entities break component rules:\n{errors}");
        }

        self.world.clear_messages();
        if delta_sec > 0.0 {
            self.deliver_multiplayer_messages();
        }
        self.write_scene_ready_if_due(delta_sec);
        self.input.put_submitted_into(&mut inputs);
        if self.locks_player_input() {
            inputs = PlayerInputs::default();
        }
        self.world.set_resource(inputs);
        self.stop_preview_at_end(tick_sec * pace.slow_motion);
        let shows_preview = self.is_preview_playing();
        let (delta_sec_shown, speed) = if shows_preview {
            (tick_sec * pace.slow_motion, pace.slow_motion)
        } else {
            (delta_sec, played_sec / tick_sec)
        };
        let is_one = |factor: f64| (factor - 1.0).abs() < 1.0e-6;
        let played = self.played_time().clone();
        self.world.set_resource(FixedTime {
            tick: self.simulation.tick,
            game_sec: played.game_sec,
            step_sec: tick_sec,
            delta_sec: delta_sec_shown as f32,
            speed,
            real_time: is_one(speed) && is_one(pace.fast_forward) && !catching_up,
            // The first tick poses what it spawns, so it waits for the animations of those.
            deterministic: span.deterministic || self.is_scene_loading(span),
            pause: if shows_preview {
                TimePause::SequencePreview
            } else if paused_by_game {
                TimePause::ByGame
            } else if time_passes {
                TimePause::None
            } else {
                TimePause::ByTools
            },
            scene_started: played.scene_started,
        });
        self.played_time_mut().game_sec += delta_sec;
        self.run_stages(|stage| stage.rules().on_fixed_tick)?;

        self.end_multiplayer_tick();
        if let Some(preview) = &mut self.sequence_preview {
            preview.seek_sec = None;
        }
        sections::time("runtime.do_requests", || self.do_what_the_tick_asked());
        frame.clear_key_changes();
        self.simulation.tick += 1;
        self.capture_keyframe_if_due();
        Ok(delta_sec)
    }

    pub(super) fn played_time(&self) -> &PlayedTime {
        let played = self.world.resource::<PlayedTime>();
        played.expect("the world was made with it")
    }
    pub(super) fn played_time_mut(&mut self) -> &mut PlayedTime {
        let played = self.world.resource_mut::<PlayedTime>();
        played.expect("the world was made with it")
    }

    fn write_scene_ready_if_due(&mut self, delta_sec: f64) {
        if delta_sec <= 0.0 {
            return;
        }
        let played = self.played_time_mut();
        played.scene_ticks += 1;
        if played.scene_ticks == SCENE_READY_IN_TICK {
            self.world.write_message(SceneReadyMessage {});
        }
    }

    fn do_what_the_tick_asked(&mut self) {
        self.do_multiplayer_requests();
        self.drop_requests_only_the_host_may_make();
        let mut asked = self.take_tick_end_requests();
        self.drop_untaken_requests();
        if let Some(count) = asked.local_players {
            self.set_local_players(count);
        }
        let save_results = self.do_save_requests(&mut asked);
        self.write_player_settings_if_changed();
        if let Some(scene) = asked.scene {
            self.load_asked_scene(scene);
        }
        // After the scene load, which empties the requests of the world.
        self.answer_save_requests(&save_results);
        self.change_screens(&asked.closed_screens, &asked.opened_screens);
    }

    fn take_tick_end_requests(&mut self) -> TickEndRequests {
        let world = &mut self.world;
        if !world.take_requests::<GameQuitRequest>().is_empty() {
            if self.replay.running().is_some() {
                info!(
                    "GameQuitRequest ignored: a replay is watched past the point where the player quit"
                );
            } else {
                self.game_quits = true;
            }
        }
        let deletes = world.take_requests::<DeleteSaveRequest>().into_iter();
        TickEndRequests {
            deletes: deletes.map(|request| request.slot).collect(),
            save: world
                .take_last_request::<SaveGameRequest>()
                .map(|request| request.slot),
            load: world
                .take_last_request::<LoadGameRequest>()
                .map(|request| request.slot),
            scene: world.take_last_request(),
            local_players: world
                .take_last_request::<LocalPlayersRequest>()
                .map(|request| request.count),
            closed_screens: world.take_requests(),
            opened_screens: world.take_requests(),
        }
    }

    fn drop_untaken_requests(&mut self) {
        let is_paused = self
            .world
            .resource::<FixedTime>()
            .is_some_and(FixedTime::is_paused);
        if is_paused {
            return;
        }
        for (name, count) in self.world.end_request_tick() {
            if self.reported_untaken_requests.insert(name) {
                warn!(
                    "Dropped {count} {name} no system took by the end of tick {}: nothing consumes it (consumer \
                     disabled or not registered; logged once per type)",
                    self.simulation.tick
                );
            }
        }
    }
}
