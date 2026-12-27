//! The Output Log page: the newest log lines, and what is wrong with the files.

use std::time::{Duration, UNIX_EPOCH};

use log::Level;
use plana_core::logging::{History, HistoryEntry};
use plana_core::string_id::StringId;
use plana_platform::disk::local_time_of_day;
use plana_ui::resources::UiRequestedAction;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::names::matches_search;
use crate::panel::{Panel, PanelAction};
use crate::shell_view::{EditorReportItem, EditorShell};

pub(crate) const LOG_ROWS: &str = "output_log_rows";
const SHOWN_LINES: usize = 500;

/// What the Output Log page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorOutputLog {
    /// Label is the line, Style its level
    pub rows: Vec<EditorReportItem>,
    /// Beside the Clear button
    pub note: String,
    /// With how many errors came since the page was last open
    pub tab_label: String,
    #[field(default = StringId::new("editor_body"))]
    pub tab_style: StringId,
    /// The whole text of the picked line, or of what is wrong with the files
    pub detail: String,
    pub detail_shown: bool,
}

#[derive(Default)]
pub struct OutputLog {
    cleared_after: u64,
    /// The newest line that the list holds. `None` makes the list again.
    listed_until: Option<u64>,
    first_listed: Option<u64>,
    /// The newest line when the page was last open.
    seen_until: u64,
    search: String,
    listed_texts: Vec<String>,
}

fn describe_line(entry: &HistoryEntry) -> String {
    let time = UNIX_EPOCH + Duration::from_nanos(entry.time_ns);
    let time = local_time_of_day(time);
    format!("{time} [{}] {}", entry.category, entry.text)
}

impl OutputLog {
    fn show_new_errors(&mut self, cx: &mut EditorContext, last: u64) {
        let is_open = cx.shell.view::<EditorShell>().bottom_panel_shown
            && cx.shell.selected_tab("tools") == StringId::new("output_log");
        if is_open {
            self.seen_until = last;
        }
        let new_errors = cx
            .commands
            .history()
            .count_after(self.seen_until, Level::Error);
        let mut label = cx.text("editor.panel.output_log");
        if new_errors > 0 {
            label.push_str(&format!(" ({new_errors})"));
        }
        let view = cx.shell.view::<EditorOutputLog>();
        view.tab_label = label;
        view.tab_style = StringId::new(if new_errors > 0 {
            "editor_error"
        } else {
            "editor_body"
        });
    }

    fn list_lines(&mut self, cx: &mut EditorContext) {
        // While a person reads further up, the first line stays, so that new lines do not push the others away.
        let first_read = self
            .first_listed
            .filter(|_| !cx.shell.is_scrolled_to_end(LOG_ROWS));
        let after = first_read.map_or(self.cleared_after, |first| {
            self.cleared_after.max(first - 1)
        });
        let limit = if self.search.is_empty() && first_read.is_none() {
            SHOWN_LINES
        } else {
            History::DEFAULT_CAPACITY
        };
        let found = cx.commands.history().read(after, Level::Info, limit);
        self.first_listed = found.entries.first().map(|entry| entry.sequence);

        let mut rows = Vec::with_capacity(found.entries.len());
        self.listed_texts.clear();
        for entry in &found.entries {
            let line = describe_line(entry);
            if !matches_search(&format!("{} {line}", entry.level), &self.search) {
                continue;
            }
            rows.push(EditorReportItem {
                label: line.replace('\n', " "),
                style: StringId::new(match entry.level {
                    Level::Error => "editor_error",
                    Level::Warn => "editor_question",
                    _ => "editor_body",
                }),
                ..EditorReportItem::default()
            });
            self.listed_texts.push(line);
        }
        let has_older = found.over_limit > 0 || found.evicted > 0;
        let note = if has_older {
            cx.text_with("editor.output_log.newest", [("count", rows.len().into())])
        } else {
            String::new()
        };
        let view = cx.shell.view::<EditorOutputLog>();
        view.rows = rows;
        view.note = note;
    }
    fn list_again(&mut self) {
        self.first_listed = None;
        self.listed_until = None;
    }

    fn clear(&mut self, cx: &mut EditorContext, _: &UiRequestedAction) {
        self.cleared_after = cx.commands.history().last_sequence();
        self.list_again();
        show_detail(cx, String::new());
    }
    fn type_search(&mut self, _: &mut EditorContext, asked: &UiRequestedAction) {
        self.search.clone_from(&asked.text);
        self.list_again();
    }
    fn pick_line(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let text = asked
            .item
            .and_then(|row| self.listed_texts.get(row as usize));
        show_detail(cx, text.cloned().unwrap_or_default());
    }
}

/// The same text a second time closes it.
fn show_detail(cx: &mut EditorContext, text: String) {
    let view = cx.shell.view::<EditorOutputLog>();
    view.detail_shown = !text.is_empty() && !(view.detail_shown && view.detail == text);
    view.detail = text;
}

fn show_file_problems(_: &mut OutputLog, cx: &mut EditorContext, _: &UiRequestedAction) {
    let problems = cx.runtime().file_problems().iter();
    let problems: Vec<_> = problems
        .map(|(path, problem)| format!("{path}\n{problem}"))
        .collect();
    cx.shell.select_page("page_output_log");
    show_detail(cx, problems.join("\n\n"));
}

impl Panel for OutputLog {
    const SCREEN: &'static str = "engine://editor/ui/panels/output_log.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorOutputLog;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.output_log_clear", Self::clear),
        ("editor.output_log_pick", Self::pick_line),
        ("editor.output_log_problems", show_file_problems),
        ("editor.output_log_search", Self::type_search),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        let last = cx.commands.history().last_sequence();
        self.show_new_errors(cx, last);
        if self.listed_until != Some(last) {
            self.listed_until = Some(last);
            self.list_lines(cx);
        }
    }
}
