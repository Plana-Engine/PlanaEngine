//! Playing the scene that is edited: play, pause, stop, step and rewind.

use plana_agent::unsaved::WorkLostBy;
use plana_core::json_object;
use plana_runtime::runtime::Runtime;

use crate::context::EditorContext;
use crate::shortcuts::ShortcutCommand;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum PlayState {
    #[default]
    Editing,
    Playing,
    Paused,
}

impl PlayState {
    pub fn of(runtime: &Runtime) -> Self {
        // A rewind runs the simulation only to play its ticks again, and pauses.
        if !runtime.is_paused() && !runtime.rewind_position().seeking {
            Self::Playing
        } else if runtime.has_play_started() {
            Self::Paused
        } else {
            Self::Editing
        }
    }
}

const SPEEDS: [f64; 8] = [0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0];

/// Something plays, or a cutscene is shown while editing.
pub(crate) fn can_stop(runtime: &Runtime) -> bool {
    PlayState::of(runtime) != PlayState::Editing || runtime.sequence_preview().is_some()
}

impl EditorContext<'_> {
    pub fn play_state(&self) -> PlayState {
        PlayState::of(self.runtime())
    }
    /// Who plays has the keys, unless a text field takes them.
    pub fn game_has_input(&self) -> bool {
        self.desk.viewport_has_focus
            && self.shell.typed_field().is_none()
            && self.play_state() == PlayState::Playing
            && self.runtime().find_open_effect().is_none()
    }

    pub fn set_paused(&mut self, paused: bool) {
        if self.run("sim_set_paused", &json_object! { "paused": paused }) {
            self.desk.person_plays = !paused;
        }
    }

    pub(crate) fn toggle_pause(&mut self) {
        let runtime = self.runtime();
        if runtime.rewind_position().seeking {
            self.say("editor.status.wait_for_rewind");
            return;
        }
        let is_paused = runtime.is_paused();
        if is_paused {
            self.finish_typing();
            if self.commands.check_play_can_start().is_err() {
                self.show_error(self.text("editor.status.save_to_play_together"));
                return;
            }
            self.desk.viewport_has_focus = true;
            if self.play_state() == PlayState::Editing && self.runtime().scene_path().is_none() {
                self.say("editor.status.plays_unsaved");
            }
        }
        self.set_paused(!is_paused);
    }

    /// Asks first when the game is in another scene with unsaved edits.
    pub(crate) fn stop_play(&mut self) {
        self.desk.viewport_has_focus = false;
        if !can_stop(self.runtime()) {
            self.say("editor.status.not_playing");
        } else if self.runtime().edits_of_left_scene().is_some() {
            self.ask_about_unsaved(WorkLostBy::LeavingOpenScene, |cx, _| {
                cx.return_to_editing();
            });
        } else {
            self.return_to_editing();
        }
    }

    pub(crate) fn return_to_editing(&mut self) {
        let was_editing = self.play_state() == PlayState::Editing;
        // A replay that an agent started holds the play, and a person has no other button that ends it.
        let runtime = self.runtime_mut();
        if runtime.is_replaying() && !runtime.rewind_position().seeking {
            runtime.stop_replay();
        }
        let Ok(stopped) = self.invoke("sim_stop", &json_object! {}) else {
            return;
        };
        if self.effect.is_some() {
            self.play_effect_from_start();
            self.say("editor.status.effect_restarted");
            return;
        }
        self.say(if was_editing {
            "editor.status.preview_ended"
        } else {
            "editor.status.stopped"
        });
        let skipped = stopped["skipped_edit_entities"].elements().len();
        if skipped > 0 {
            let note = self.text_with("editor.status.restore_skipped", [("count", skipped.into())]);
            self.add_status(&format!("; {note}"));
        }
    }

    pub(crate) fn step_one_tick(&mut self) {
        let runtime = self.runtime();
        let rewind = runtime.rewind_position();
        if rewind.seeking {
            return;
        }
        if !runtime.is_paused() {
            self.set_paused(true);
            return;
        }
        // Inside the recorded play a step forward stays on it; at its end it plays a new tick.
        match rewind.next_tick_sec {
            Some(next) if self.play_state() == PlayState::Paused => self.rewind_to(next),
            _ => self.runtime_mut().step_while_paused(1),
        }
    }

    pub(crate) fn step_back_one_tick(&mut self) {
        let rewind = self.runtime().rewind_position();
        if rewind.past_recording {
            self.say("editor.timeline.full");
        } else if self.play_state() != PlayState::Paused || rewind.current_sec <= 0.0 {
            self.say("editor.status.nothing_to_step_back");
        } else {
            self.rewind_to(rewind.previous_tick_sec);
        }
    }

    /// The next frames play the ticks up to that time again.
    pub fn rewind_to(&mut self, time_sec: f64) {
        let runtime = self.runtime();
        let rewind = runtime.rewind_position();
        if rewind.seeking || rewind.length_sec <= 0.0 {
            return;
        }
        if !runtime.is_paused() {
            self.set_paused(true);
        }
        if let Err(error) = self.runtime_mut().rewind_to(time_sec.max(0.0)) {
            let reason = [("reason", error.message.into())];
            self.show_error(self.text_with("editor.status.rewind_failed", reason));
        }
    }

    pub(crate) fn change_play_speed(&mut self, command: ShortcutCommand) {
        const NEAR: f64 = 1.0e-6;
        let now = self.runtime().play_speed();
        let is_faster = command == ShortcutCommand::PlayFaster;
        let next = if is_faster {
            SPEEDS.iter().find(|speed| **speed > now + NEAR)
        } else {
            SPEEDS.iter().rev().find(|speed| **speed < now - NEAR)
        };
        match next {
            Some(speed) => self.set_play_speed(*speed),
            None if is_faster => self.say("editor.status.fastest"),
            None => self.say("editor.status.slowest"),
        }
    }
    pub(crate) fn set_play_speed(&mut self, speed: f64) {
        self.run("sim_set_speed", &json_object! { "speed": speed });
    }
}
