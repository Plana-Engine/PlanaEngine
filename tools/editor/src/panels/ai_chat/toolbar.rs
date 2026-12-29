use plana_agent::ai_chat::entries::AgentActivity;
use plana_core::names::shorten;
use plana_core::string_id::StringId;

use super::{AiChat, EditorChat};
use crate::context::EditorContext;

const MAX_STEP_BYTES: usize = 60;

/// What the agent does, and what the button beside it would do.
struct ChatStatus {
    key: &'static str,
    style: &'static str,
    /// `None` when there is nothing to stop.
    button_tip: Option<&'static str>,
}

impl AiChat {
    /// The agent asks how to sign in, or the person does it in the browser.
    pub(super) fn is_waiting_for_sign_in(&self) -> bool {
        let chat = &self.chat;
        chat.is_signing_in() || (chat.is_running() && !chat.is_opening() && !chat.is_ready())
    }

    fn status(&self, cx: &EditorContext) -> ChatStatus {
        let chat = &self.chat;
        let status = |key, style, button_tip| ChatStatus {
            key,
            style,
            button_tip,
        };
        let stops_reply = Some("editor.chat.stop_tip");
        if self.is_downloading() {
            let tip = Some("editor.chat.stop_download_tip");
            status("editor.chat.downloading", "editor_muted", tip)
        } else if self.is_waiting_for_sign_in() {
            let tip = Some("editor.chat.stop_sign_in_tip");
            status("editor.chat.signing_in", "editor_question", tip)
        } else if chat.is_opening() {
            let tip = Some("editor.chat.stop_connecting_tip");
            status("editor.chat.connecting", "editor_muted", tip)
        } else if chat.is_waiting_for_permission() {
            status("editor.chat.waiting", "editor_question", stops_reply)
        } else if cx.rebuild.is_pending() && !chat.is_answering() {
            let key = if chat.has_held_message() {
                "editor.chat.build_message_waits"
            } else {
                "editor.chat.build_runs"
            };
            status(key, "editor_muted", Some("editor.chat.stop_build_tip"))
        } else if chat.is_busy() {
            let key = if chat.current_step().is_some() {
                "editor.chat.working_on"
            } else {
                match chat.activity() {
                    AgentActivity::Thinking => "editor.chat.thinking",
                    AgentActivity::Writing => "editor.chat.writing",
                    AgentActivity::UsingTools => "editor.chat.working",
                }
            };
            status(key, "editor_muted", stops_reply)
        } else if !chat.is_running() {
            status("editor.chat.not_connected", "editor_question", None)
        } else if self.has_new_reply {
            status("editor.chat.new_reply", "editor_question", None)
        } else {
            status("editor.chat.connected", "editor_body", None)
        }
    }

    pub(super) fn update_toolbar(&self, cx: &mut EditorContext) {
        let chat = &self.chat;
        let status = self.status(cx);
        let is_running = chat.is_running();
        let (button, button_tip) = match status.button_tip {
            Some(tip) => ("editor.chat.stop", tip),
            None if is_running => ("editor.chat.stop", "editor.chat.stop_tip"),
            None => ("editor.chat.connect", "editor.chat.connect_tip"),
        };
        let mode_id = chat.current_mode_id();
        let mode = chat
            .modes()
            .iter()
            .find(|mode| Some(mode.id.as_str()) == mode_id);
        let mode_name = mode
            .map(|mode| mode.name.as_str())
            .filter(|name| !name.is_empty());
        let undo_tip = self.undo.describe(cx);
        let undo_disabled = !self.undo.can_undo(cx.commands) || chat.is_busy();
        let (errors, warnings) = self.count_new_problems(cx);
        let icon_style = if is_running && !self.is_waiting_for_sign_in() {
            "editor_icon_play"
        } else {
            "editor_icon_muted"
        };
        let log_style = if errors > 0 {
            "editor_error"
        } else {
            "editor_question"
        };
        let percent = chat.context_use().map(|context| {
            let used = context.used_tokens.saturating_mul(100);
            (used / context.window_tokens.max(1)).min(100)
        });

        // A question waits for the person, not they for the AI.
        let is_working = status.button_tip.is_some() && status.style != "editor_question";

        let view = cx.shell.view::<EditorChat>();
        view.show_agent = self.agent().is_some();
        view.agent = self
            .agent()
            .map_or_else(String::new, |agent| agent.display_name.clone());
        view.show_mode = is_running && !chat.modes().is_empty();
        mode_name
            .or(mode_id)
            .unwrap_or_default()
            .clone_into(&mut view.mode);
        view.status = StringId::new(status.key);
        view.status_text = shorten(chat.current_step().unwrap_or_default(), MAX_STEP_BYTES);
        view.status_style = StringId::new(status.style);
        view.show_working = is_working;
        view.status_icon_style = StringId::new(icon_style);
        view.button = StringId::new(button);
        view.button_tip = StringId::new(button_tip);
        view.button_disabled = is_running && status.button_tip.is_none();
        view.undo_disabled = undo_disabled;
        view.undo_tip = undo_tip;
        view.show_context = percent.is_some();
        view.context_percent = percent.unwrap_or(0);
        view.show_log = errors + warnings > 0;
        view.log_errors = errors as u64;
        view.log_warnings = warnings as u64;
        view.log_style = StringId::new(log_style);
    }
}
