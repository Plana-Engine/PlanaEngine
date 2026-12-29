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

const MESSAGE_ROW: &str = "engine://editor/ui/chat_rows/message.ui.json";
const DETAIL_ROW: &str = "engine://editor/ui/chat_rows/detail.ui.json";
const DETAIL_OPEN_ROW: &str = "engine://editor/ui/chat_rows/detail_open.ui.json";
const CHOICE_ROW: &str = "engine://editor/ui/chat_rows/choice.ui.json";

/// One row of the Editor's AI Chat
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorChatItem {
    /// The row's screen; empty = a line of text
    pub template: String,
    /// Who speaks, what a click opens, or an answer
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
    /// The steps of a finished turn.
    Steps(u32),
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
    open_turns: BTreeSet<u32>,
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
            open_turns: BTreeSet::new(),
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
        fn flip<T: Ord>(open: &mut BTreeSet<T>, row: T) {
            if !open.remove(&row) {
                open.insert(row);
            }
        }
        match row {
            Row::Omitted(_) => self.limit += SHOWN_ROWS,
            Row::Steps(turn) => flip(&mut self.open_turns, turn),
            Row::Entry(entry) => flip(&mut self.toggled_entries, entry),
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

    fn keep_newest(&self, rows: &mut Vec<Row>) {
        let omitted = rows.len().saturating_sub(self.limit);
        if omitted > 0 {
            rows.splice(..omitted, [Row::Omitted(omitted)]);
        }
    }

    fn list(&self, chat: &ChatSession) -> Vec<Row> {
        let mut closed = Vec::new();
        let mut last_turn = 0;
        for (place, entry) in chat.entries().iter().enumerate() {
            match entry.folded_into_turn {
                None => {
                    closed.push(Row::Entry(place));
                    if entry.answer.is_none() {
                        let choices = 0..entry.choices.len();
                        closed.extend(choices.map(|choice| Row::Choice {
                            entry: place,
                            choice,
                        }));
                    }
                }
                Some(turn) if turn > last_turn => {
                    last_turn = turn;
                    closed.push(Row::Steps(turn));
                }
                Some(_) => {}
            }
        }
        self.keep_newest(&mut closed);

        let mut rows = Vec::with_capacity(closed.len());
        for row in closed {
            rows.push(row);
            if let Row::Steps(turn) = row
                && self.open_turns.contains(&turn)
            {
                let mut steps: Vec<_> = list_steps(chat, turn)
                    .map(|(place, _)| Row::Entry(place))
                    .collect();
                self.keep_newest(&mut steps);
                rows.append(&mut steps);
            }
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
            Row::Steps(turn) => EditorChatItem {
                template: DETAIL_ROW.to_owned(),
                title: with_arrow(
                    self.open_turns.contains(&turn),
                    &describe_steps(cx, chat, turn),
                ),
                style: StringId::new("editor_muted"),
                ..EditorChatItem::default()
            },
            Row::Omitted(count) => EditorChatItem {
                template: DETAIL_ROW.to_owned(),
                title: cx.text_with("editor.chat.omitted", [("count", count.into())]),
                style: StringId::new("editor_muted"),
                ..EditorChatItem::default()
            },
            Row::Waiting(place) => {
                let message = chat.waiting_messages().nth(place);
                let is_from_person = message.is_some_and(|message| message.from_person);
                EditorChatItem {
                    template: MESSAGE_ROW.to_owned(),
                    title: cx.text(if is_from_person {
                        "editor.chat.you_waiting"
                    } else {
                        "editor.chat.engine_waiting"
                    }),
                    text: message.map_or_else(String::new, |message| {
                        with_files(cx, &message.text, &message.files)
                    }),
                    style: StringId::new("editor_chat_user"),
                }
            }
        }
    }
}

fn list_steps(chat: &ChatSession, turn: u32) -> impl Iterator<Item = (usize, &ChatEntry)> {
    let entries = chat.entries().iter().enumerate();
    entries.filter(move |(_, entry)| entry.folded_into_turn == Some(turn))
}

fn describe_steps(cx: &EditorContext, chat: &ChatSession, turn: u32) -> String {
    let count = |is_counted: fn(EntryKind) -> bool| {
        list_steps(chat, turn)
            .filter(|(_, entry)| is_counted(entry.kind))
            .count()
    };
    let failed = count(|kind| kind == EntryKind::ToolResult { failed: true });
    let key = if failed > 0 {
        "editor.chat.steps_failed"
    } else {
        "editor.chat.steps"
    };
    let calls = count(|kind| kind == EntryKind::ToolCall);
    let messages = count(|kind| kind == EntryKind::Assistant);
    cx.text_with(
        key,
        [
            ("calls", calls.into()),
            ("messages", messages.into()),
            ("failed", failed.into()),
        ],
    )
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
    let with_name = |key, name: &str| cx.text_with(key, [(name, entry.text.as_str().into())]);
    let message = |speaker: String, style| EditorChatItem {
        template: MESSAGE_ROW.to_owned(),
        title: speaker,
        text: with_files(cx, &entry.text, &entry.files),
        style: StringId::new(style),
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
        EntryKind::User => message(cx.text("editor.chat.you"), "editor_chat_user"),
        EntryKind::Assistant => message("AI".to_owned(), "editor_chat_ai"),
        EntryKind::ToolCall => {
            let title = with_name("editor.chat.tool_call", "name");
            detail(&title, "editor_body", is_toggled)
        }
        EntryKind::ToolResult { failed } => {
            let title = with_name("editor.chat.tool_result", "name");
            let style = if failed {
                "editor_error"
            } else {
                "editor_body"
            };
            detail(&title, style, is_toggled)
        }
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
            let (title, style) = with_answer(with_name("editor.chat.allow_question", "action"));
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
