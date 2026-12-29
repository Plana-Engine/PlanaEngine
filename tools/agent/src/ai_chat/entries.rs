//! What the chat shows, one entry under the other.

use std::collections::HashMap;
use std::path::PathBuf;

use plana_core::json::Json;
use plana_core::names::shorten;

use super::attachments::PersonMessage;
use super::tool_text::{content_text, describe_tool_call, tool_title};

/// What a person is asked to allow is shown whole; only a text no person reads through is cut, and says so.
const MAX_QUESTION_BYTES: usize = 32000;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EntryKind {
    User,
    Assistant,
    Status,
    Error,
    PermissionRequest,
    /// The chat itself asks the person something.
    Question,
}

/// Something to pick, as the agent names it: an answer, a mode or a way to sign in.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Choice {
    pub id: String,
    pub name: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ChatEntry {
    pub kind: EntryKind,
    pub text: String,
    pub detail: String,
    /// Sent by the person with the text.
    pub files: Vec<PathBuf>,
    pub choices: Vec<Choice>,
    /// The name of the choice that was made, or how the question was settled.
    pub answer: Option<String>,
    /// The agent said more later in the same turn, so this was only a word between its steps.
    pub is_replaced: bool,
}

/// What the agent does in the turn that runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AgentActivity {
    Thinking,
    Writing,
    UsingTools,
}

#[derive(Default)]
pub(super) struct Transcript {
    entries: Vec<ChatEntry>,
    revision: u64,
    /// The agent's words and, in a replayed conversation, the person's are added to these.
    streaming: Option<usize>,
    replayed_user: Option<usize>,
    /// What the agent said last in the turn that runs.
    turn_answer: Option<usize>,
    /// What the agent told about each tool call that did not end; a later message names only what changed.
    tool_calls: HashMap<String, Json>,
}

impl Transcript {
    pub fn entries(&self) -> &[ChatEntry] {
        &self.entries
    }
    /// Another number whenever something changed.
    pub fn revision(&self) -> u64 {
        self.revision
    }
    pub fn touch(&mut self) {
        self.revision += 1;
    }

    /// Returns the new entry's index.
    pub fn push(&mut self, kind: EntryKind, text: impl Into<String>) -> usize {
        self.push_detailed(kind, text, String::new())
    }
    pub fn push_detailed(
        &mut self,
        kind: EntryKind,
        text: impl Into<String>,
        detail: String,
    ) -> usize {
        self.entries.push(ChatEntry {
            kind,
            text: text.into(),
            detail,
            files: Vec::new(),
            choices: Vec::new(),
            answer: None,
            is_replaced: false,
        });
        self.touch();
        self.entries.len() - 1
    }
    pub fn push_user(&mut self, sent: PersonMessage) -> usize {
        let entry = self.push(EntryKind::User, sent.text);
        self.entries[entry].files = sent.files;
        entry
    }
    pub fn ask(&mut self, text: String, choices: Vec<Choice>) -> usize {
        let entry = self.push(EntryKind::Question, text);
        self.entries[entry].choices = choices;
        entry
    }
    pub fn change_text(&mut self, entry: usize, text: String) {
        if let Some(entry) = self.entries.get_mut(entry)
            && entry.text != text
        {
            entry.text = text;
            self.touch();
        }
    }
    /// Does nothing to a question that has its answer.
    pub fn close(&mut self, entry: usize, answer: &str) {
        if let Some(entry) = self.entries.get_mut(entry)
            && entry.answer.is_none()
        {
            entry.answer = Some(answer.to_owned());
            self.touch();
        }
    }
    /// False when the question has its answer or has no such choice.
    pub fn choose(&mut self, entry: usize, choice_id: &str) -> bool {
        let open = self.entries.get(entry);
        let Some(open) = open.filter(|entry| entry.answer.is_none()) else {
            return false;
        };
        let choice = open.choices.iter().find(|choice| choice.id == choice_id);
        let Some(name) = choice.map(|choice| choice.name.clone()) else {
            return false;
        };
        self.close(entry, &name);
        true
    }

    /// What comes next from the agent begins a new entry.
    pub fn end_streaming(&mut self) {
        self.streaming = None;
    }

    /// What comes next from the agent leaves the words of this turn as they are.
    pub fn end_turn(&mut self) {
        self.replayed_user = None;
        self.turn_answer = None;
        self.tool_calls.clear();
    }
    pub fn activity(&self) -> AgentActivity {
        if !self.tool_calls.is_empty() {
            AgentActivity::UsingTools
        } else if self.streaming.is_some() {
            AgentActivity::Writing
        } else {
            AgentActivity::Thinking
        }
    }

    pub fn add_agent_text(&mut self, update: &Json) {
        let text = content_text(&update["content"]);
        if text.is_empty() {
            return;
        }
        self.replayed_user = None;
        if let Some(entry) = self.streaming {
            self.append(entry, &text);
            return;
        }
        let entry = self.push(EntryKind::Assistant, text);
        self.streaming = Some(entry);
        if let Some(earlier) = self.turn_answer.replace(entry) {
            self.entries[earlier].is_replaced = true;
        }
    }

    /// `sent`: a part of a message that the agent repeats.
    pub fn add_user_message(&mut self, sent: PersonMessage, begins_turn: bool) {
        self.streaming = None;
        if sent == PersonMessage::default() {
            return;
        }
        match self.replayed_user {
            Some(entry) if entry + 1 == self.entries.len() => {
                self.append(entry, &sent.text);
                self.entries[entry].files.extend(sent.files);
                self.touch();
            }
            _ => {
                if begins_turn {
                    self.end_turn();
                }
                self.replayed_user = Some(self.push_user(sent));
            }
        }
    }

    fn append(&mut self, entry: usize, text: &str) {
        if !text.is_empty() {
            self.entries[entry].text += text;
            self.touch();
        }
    }

    fn keep_tool_call(&mut self, update: &Json) -> &Json {
        let id = update.str_or("toolCallId", "").to_owned();
        let known = self.tool_calls.entry(id).or_insert_with(Json::object);
        for field in ["title", "rawInput", "content"] {
            let told = &update[field];
            if !told.is_null() {
                known.set(field, told.clone());
            }
        }
        known
    }

    pub fn add_tool_call(&mut self, update: &Json) {
        self.streaming = None;
        self.replayed_user = None;
        self.update_tool_call(update);
    }
    pub fn update_tool_call(&mut self, update: &Json) {
        self.keep_tool_call(update);
        if matches!(update.str_or("status", ""), "completed" | "failed") {
            self.tool_calls.remove(update.str_or("toolCallId", ""));
        }
    }

    pub fn ask_permission(&mut self, tool_call: &Json, choices: Vec<Choice>) -> usize {
        self.streaming = None;
        let tool_call = self.keep_tool_call(tool_call);
        let title = tool_title(tool_call);
        let detail = shorten(&describe_tool_call(tool_call), MAX_QUESTION_BYTES);
        let entry = self.push_detailed(EntryKind::PermissionRequest, title, detail);
        self.entries[entry].choices = choices;
        entry
    }

    pub fn clear(&mut self) {
        let changed = !self.entries.is_empty();
        *self = Self {
            revision: self.revision + u64::from(changed),
            ..Self::default()
        };
    }
}
