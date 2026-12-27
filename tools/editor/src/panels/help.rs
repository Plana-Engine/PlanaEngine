//! The engine help window: the topics at the left, the picked one's text at the right.

use plana_core::string_id::StringId;
use plana_world::{Reflect, Resource};

use crate::context::{EditorContext, Window};
use crate::help_topics::{HelpLine, HelpShape, HelpTopic, fill_help_keys, help_file, parse_help};
use crate::panel::{Panel, PanelAction};
use crate::shell_view::EditorReportItem;

/// What the engine help window shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorHelp {
    pub shown: bool,
    pub topics: Vec<EditorReportItem>,
    pub lines: Vec<EditorReportItem>,
}

#[derive(Default)]
pub struct HelpWindow {
    /// While the window is open.
    topics: Option<Vec<HelpTopic>>,
    picked: usize,
}

fn describe_topic(topic: &HelpTopic, is_picked: bool) -> EditorReportItem {
    EditorReportItem {
        label: topic.title.clone(),
        style: StringId::new(if is_picked { "editor_selected" } else { "row" }),
        ..EditorReportItem::default()
    }
}

impl HelpWindow {
    fn read_topics(&mut self, cx: &mut EditorContext) {
        let file = help_file(cx.shell.language());
        match cx.runtime().files().read_bytes(&file) {
            Ok(text) => self.topics = Some(parse_help(&String::from_utf8_lossy(&text))),
            Err(error) => {
                let reason = [("reason", error.message.into())];
                cx.show_error(cx.text_with("editor.status.help_failed", reason));
                cx.show_window(None);
            }
        }
    }
}

impl Panel for HelpWindow {
    const SCREEN: &'static str = "engine://editor/ui/panels/help.ui.json";
    const PARENT: &'static str = "root";
    type View = EditorHelp;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] =
        &[("editor.help_topic", |window, cx, asked| {
            if let Some(item) = asked.item {
                window.picked = item as usize;
                cx.shell.scroll_to_start("help_lines");
            }
        })];

    fn update(&mut self, cx: &mut EditorContext) {
        if cx.desk.open_window != Some(Window::Help) {
            self.topics = None;
        } else if self.topics.is_none() {
            self.read_topics(cx);
        }
        let topics = self.topics.as_deref().unwrap_or_default();
        let Some(picked) = topics.get(self.picked).or(topics.first()) else {
            *cx.shell.view() = EditorHelp::default();
            return;
        };
        let no_key = format!("({})", cx.text("editor.shortcut.no_key"));
        let describe_line = |line: &HelpLine| {
            let bullet = if line.shape == HelpShape::Bullet {
                "•  "
            } else {
                ""
            };
            let text = fill_help_keys(&line.text, &cx.preferences.keys, &no_key);
            let is_heading = line.shape == HelpShape::Heading;
            EditorReportItem {
                label: format!("{bullet}{text}"),
                style: StringId::new(if is_heading {
                    "editor_heading"
                } else {
                    "editor_body"
                }),
                ..EditorReportItem::default()
            }
        };
        let view = EditorHelp {
            shown: true,
            topics: topics
                .iter()
                .map(|topic| describe_topic(topic, std::ptr::eq(topic, picked)))
                .collect(),
            lines: picked.lines.iter().map(describe_line).collect(),
        };
        *cx.shell.view() = view;
    }
}
