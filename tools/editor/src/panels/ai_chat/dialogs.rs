use crate::context::EditorContext;
use crate::dialogs::{Dialog, DialogChoice, DialogState, EditorDialog, Next, Picker};

use super::AiChat;

/// Asks before the conversation ends.
pub(super) struct NewChat {
    /// By its id. `None` keeps the one there is.
    pub agent: Option<String>,
}

impl Dialog for NewChat {
    fn show(&self, cx: &EditorContext, _state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.new_chat");
        view.add_line(cx.text("editor.dialog.new_chat_note"));
        view.confirm = cx.text("editor.chat.new");
    }
    fn confirm(&mut self, cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        let agent = self.agent.take();
        cx.later(move |cx, panels| panels.ai_chat.start_new_chat(cx, agent.as_deref()));
        Next::Close
    }
}

/// Asks before files go back to what they were before a reply.
pub(super) struct UndoReply {
    pub files: Vec<String>,
}

impl Dialog for UndoReply {
    fn show(&self, cx: &EditorContext, _state: &DialogState, view: &mut EditorDialog) {
        const MOST_FILES: usize = 10;
        view.title = cx.text("editor.dialog.undo_reply");
        view.add_line(cx.text("editor.dialog.undo_reply_files"));
        for file in self.files.iter().take(MOST_FILES) {
            view.add_line(format!("  {file}"));
        }
        if self.files.len() > MOST_FILES {
            let more = [("count", (self.files.len() - MOST_FILES).into())];
            view.add_styled_line(
                cx.text_with("editor.dialog.unsaved_more", more),
                "editor_muted",
            );
        }
        view.confirm = cx.text("editor.item.undo");
    }
    fn confirm(&mut self, cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        let files = std::mem::take(&mut self.files);
        cx.later(move |cx, panels| panels.ai_chat.undo_reply(cx, &files));
        Next::Close
    }
}

impl AiChat {
    pub(super) fn ask_for_agent(&mut self, cx: &mut EditorContext) {
        self.read_agents();
        let choices = self.agents.iter().enumerate().map(|(place, agent)| {
            let is_selected = place == self.selected_agent;
            let detail = if is_selected {
                cx.text("editor.chat.agent_selected")
            } else if self.find_program(agent).is_some() {
                String::new()
            } else {
                cx.text("editor.chat.agent_missing")
            };
            let id = agent.id.clone();
            DialogChoice {
                label: agent.display_name.clone(),
                detail,
                tile: None,
                run: Box::new(move |cx, panels| {
                    if !is_selected {
                        panels.ai_chat.ask_for_new_chat(cx, Some(id));
                    }
                }),
            }
        });
        let choices = choices.collect();
        ask_to_pick(cx, "editor.dialog.pick_agent", choices);
    }

    pub(super) fn ask_for_mode(&mut self, cx: &mut EditorContext) {
        let current = self.chat.current_mode_id();
        let choices = self.chat.modes().iter().map(|mode| {
            let is_selected = current == Some(mode.id.as_str());
            let id = mode.id.clone();
            DialogChoice {
                label: mode.name.clone(),
                detail: if is_selected {
                    cx.text("editor.chat.agent_selected")
                } else {
                    String::new()
                },
                tile: None,
                run: Box::new(move |_, panels| panels.ai_chat.pick_mode(id)),
            }
        });
        let choices = choices.collect();
        ask_to_pick(cx, "editor.dialog.pick_chat_mode", choices);
    }

    /// Asks first when there is something to lose.
    pub(crate) fn ask_for_new_chat(&mut self, cx: &mut EditorContext, agent: Option<String>) {
        if self.has_conversation(cx) {
            cx.open_dialog(NewChat { agent });
        } else {
            self.start_new_chat(cx, agent.as_deref());
        }
    }
}

fn ask_to_pick(cx: &mut EditorContext, title: &str, choices: Vec<DialogChoice>) {
    let title = cx.text(title);
    cx.open_dialog(Picker {
        title,
        confirm: "editor.dialog.choose",
        choices,
        clear: None,
    });
}
