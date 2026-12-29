//! The rows of the conversation.

use std::collections::BTreeSet;
use std::path::PathBuf;

use plana_agent::ai_chat::ChatSession;
use plana_agent::ai_chat::entries::{ChatEntry, EntryKind};
use plana_core::string_id::StringId;
use plana_world::Reflect;

use super::attachments::name_of;
use crate::context::EditorContext;

/// The newest rows. The row above them shows as many more.
pub const SHOWN_ROWS: usize = 120;

const AI_MESSAGE_ROW: &str = "engine://editor/ui/chat_rows/ai_message.ui.json";
const PERSON_MESSAGE_ROW: &str = "engine://editor/ui/chat_rows/person_message.ui.json";
const PERSON_WAITING_ROW: &str = "engine://editor/ui/chat_rows/person_waiting.ui.json";
const DETAIL_ROW: &str = "engine://editor/ui/chat_rows/detail.ui.json";
const DETAIL_OPEN_ROW: &str = "engine://editor/ui/chat_rows/detail_open.ui.json";
const CHOICE_ROW: &str = "engine://editor/ui/chat_rows/choice.ui.json";

/// One row of the Editor's AI Chat
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorChatItem {
    /// The row's screen; empty = a line of text
    pub template: String,
    /// What a click opens, or an answer
    pub title: String,
    pub text: String,
    /// Of the title, or of a line of text
    #[field(default = StringId::new("editor_body"))]
    pub style: StringId,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum Row {
    Entry(usize),
    /// An answer button of the question above it.
    Choice {
        entry: usize,
        choice: usize,
    },
    /// How many earlier rows are left out.
    Omitted(usize),
    /// By its place in the line of messages that wait.
    Waiting(usize),
}

pub(super) struct Rows {
    shown: Vec<Row>,
    limit: usize,
    /// Entries whose details were opened, or closed for a question without an answer.
    toggled_entries: BTreeSet<usize>,
    /// The revision of the chat and the language that `shown` was made for.
    made_for: Option<(u64, String)>,
    /// Since the last frame: the conversation keeps its place then.
    was_toggled: bool,
}

impl Default for Rows {
    fn default() -> Self {
        Self {
            shown: Vec::new(),
            limit: SHOWN_ROWS,
            toggled_entries: BTreeSet::new(),
            made_for: None,
            was_toggled: false,
        }
    }
}

impl Rows {
    pub fn get(&self, row: usize) -> Option<Row> {
        self.shown.get(row).copied()
    }
    pub fn take_was_toggled(&mut self) -> bool {
        std::mem::take(&mut self.was_toggled)
    }

    /// Opens or closes what is behind the row.
    pub fn toggle(&mut self, row: Row) {
        match row {
            Row::Omitted(_) => self.limit += SHOWN_ROWS,
            Row::Entry(entry) => {
                if !self.toggled_entries.remove(&entry) {
                    self.toggled_entries.insert(entry);
                }
            }
            Row::Choice { .. } | Row::Waiting(_) => return,
        }
        self.made_for = None;
        self.was_toggled = true;
    }

    /// Returns the rows when they changed.
    pub fn update(
        &mut self,
        cx: &EditorContext,
        chat: &ChatSession,
    ) -> Option<Vec<EditorChatItem>> {
        let now = (chat.revision(), cx.shell.language());
        let is_same = |(revision, language): &(u64, String)| (*revision, language.as_str()) == now;
        if self.made_for.as_ref().is_some_and(is_same) {
            return None;
        }
        self.made_for = Some((now.0, now.1.to_owned()));
        self.shown = self.list(chat);
        let items = self.shown.iter().map(|&row| self.describe(cx, chat, row));
        Some(items.collect())
    }

    fn list(&self, chat: &ChatSession) -> Vec<Row> {
        let mut rows = Vec::new();
        let entries = chat.entries().iter().enumerate();
        for (place, entry) in entries.filter(|(_, entry)| !entry.is_replaced) {
            rows.push(Row::Entry(place));
            if entry.answer.is_none() {
                let choices = 0..entry.choices.len();
                rows.extend(choices.map(|choice| Row::Choice {
                    entry: place,
                    choice,
                }));
            }
        }
        let omitted = rows.len().saturating_sub(self.limit);
        if omitted > 0 {
            rows.splice(..omitted, [Row::Omitted(omitted)]);
        }
        rows.extend((0..chat.waiting_messages().count()).map(Row::Waiting));
        rows
    }

    fn describe(&self, cx: &EditorContext, chat: &ChatSession, row: Row) -> EditorChatItem {
        match row {
            Row::Entry(place) => {
                let is_toggled = self.toggled_entries.contains(&place);
                describe_entry(cx, &chat.entries()[place], is_toggled)
            }
            Row::Choice { entry, choice } => EditorChatItem {
                template: CHOICE_ROW.to_owned(),
                title: chat.entries()[entry].choices[choice].name.clone(),
                ..EditorChatItem::default()
            },
            Row::Omitted(count) => EditorChatItem {
                template: DETAIL_ROW.to_owned(),
                title: cx.text_with("editor.chat.omitted", [("count", count.into())]),
                style: StringId::new("editor_muted"),
                ..EditorChatItem::default()
            },
            Row::Waiting(place) => {
                let Some(message) = chat.waiting_messages().nth(place) else {
                    return EditorChatItem::default();
                };
                let text = with_files(cx, &message.text, &message.files);
                if message.from_person {
                    EditorChatItem {
                        template: PERSON_WAITING_ROW.to_owned(),
                        text,
                        ..EditorChatItem::default()
                    }
                } else {
                    EditorChatItem {
                        text: format!("{}\n{text}", cx.text("editor.chat.engine_waiting")),
                        style: StringId::new("editor_muted"),
                        ..EditorChatItem::default()
                    }
                }
            }
        }
    }
}

fn with_arrow(is_open: bool, title: &str) -> String {
    format!("{} {title}", if is_open { "▼" } else { "▶" })
}

fn with_files(cx: &EditorContext, text: &str, files: &[PathBuf]) -> String {
    if files.is_empty() {
        return text.to_owned();
    }
    let names: Vec<_> = files.iter().map(|file| name_of(file)).collect();
    let line = cx.text_with("editor.chat.attached", [("files", names.join(", ").into())]);
    if text.is_empty() {
        line
    } else {
        format!("{text}\n{line}")
    }
}

fn describe_entry(cx: &EditorContext, entry: &ChatEntry, is_toggled: bool) -> EditorChatItem {
    let message = |template: &str| EditorChatItem {
        template: template.to_owned(),
        text: with_files(cx, &entry.text, &entry.files),
        ..EditorChatItem::default()
    };
    let line = |text: String, style| EditorChatItem {
        text,
        style: StringId::new(style),
        ..EditorChatItem::default()
    };
    let detail = |title: &str, style, is_open| EditorChatItem {
        template: if is_open { DETAIL_OPEN_ROW } else { DETAIL_ROW }.to_owned(),
        title: with_arrow(is_open, title),
        text: if entry.detail.is_empty() {
            cx.text("editor.chat.empty")
        } else {
            entry.detail.clone()
        },
        style: StringId::new(style),
    };
    let with_answer = |question: String| match &entry.answer {
        Some(answer) => (format!("{question} {answer}"), "editor_muted"),
        None => (question, "editor_question"),
    };
    match entry.kind {
        EntryKind::User => message(PERSON_MESSAGE_ROW),
        EntryKind::Assistant => message(AI_MESSAGE_ROW),
        EntryKind::Status | EntryKind::Error => {
            let style = if entry.kind == EntryKind::Error {
                "editor_error"
            } else {
                "editor_muted"
            };
            if entry.detail.is_empty() {
                line(entry.text.clone(), style)
            } else {
                detail(&entry.text, style, is_toggled)
            }
        }
        EntryKind::PermissionRequest => {
            let (title, style) = with_answer(cx.text_with(
                "editor.chat.allow_question",
                [("action", entry.text.as_str().into())],
            ));
            // A person reads what they are asked to allow.
            let is_open_question = entry.answer.is_none();
            detail(&title, style, is_toggled != is_open_question)
        }
        EntryKind::Question => {
            let (text, style) = with_answer(entry.text.clone());
            line(text, style)
        }
    }
}
