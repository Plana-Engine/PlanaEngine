//! The ViewModel of the results: its lines come in one after another and count up, then the grade slams in. The Model
//! is `report`.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::with_commas;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::report::Report;
use super::ui_pages::{UiPages, turn_page};

const PAGE: &str = "results";
const FIRST_LINE_SEC: f32 = 0.5;
/// Between two lines
const LINE_SEC: f32 = 0.28;
/// How long a number counts up
const COUNT_SEC: f32 = 0.6;

/// UI showcase: how far the results have come in
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct ReportProgress {
    #[field(transient, read_only)]
    pub played_sec: f32,
    /// How often the grade came in
    #[field(transient, read_only)]
    pub grade_plays: u32,
}

/// What the player does with the results.
#[derive(Clone, Debug, UiActions)]
pub enum ReportAction {
    PlayAgain,
}

/// When the line comes in. The score is one more line, after the last.
fn line_start_sec(line: usize) -> f32 {
    FIRST_LINE_SEC + LINE_SEC * line as f32
}

/// The grade slams in once the score has counted up.
fn is_grade_in(report: &Report, played_sec: f32) -> bool {
    played_sec >= line_start_sec(report.lines.len()) + COUNT_SEC
}

fn play_report(
    actions: Actions<ReportAction>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    reports: Query<&Report>,
    mut progress: ResMut<ReportProgress>,
) {
    let Some(report) = reports.first() else {
        return;
    };
    let starts_again = actions.iter().next().is_some();
    let is_playing = pages.shows(PAGE) && pages.open_sec > 0.0 && !starts_again;
    let was_grade_in = is_grade_in(report, progress.played_sec);
    progress.played_sec = if is_playing {
        progress.played_sec + time.delta_sec
    } else {
        0.0
    };
    if !was_grade_in && is_grade_in(report, progress.played_sec) {
        progress.grade_plays += 1;
    }
}

/// UI showcase: a line of the results, as the screen shows it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ReportLineItem {
    pub name_key: String,
    pub amount: String,
    pub record: bool,
}

/// UI showcase: the results that have come in so far
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ReportViewModel {
    pub lines: Vec<ReportLineItem>,
    pub score: String,
    pub grade_key: String,
    pub score_shown: bool,
    pub grade_shown: bool,
    /// Goes up when the grade comes in, to play its clip
    pub grade_plays: u32,
}

/// The number as it counts up, `sec` after it came in.
fn counted_to(amount: u32, sec: f32) -> String {
    let part = (sec / COUNT_SEC).clamp(0.0, 1.0);
    let eased = 1.0 - (1.0 - part) * (1.0 - part);
    with_commas((amount as f32 * eased).round() as u32)
}

fn report_view_model(reports: Query<&Report>, progress: Res<ReportProgress>) -> ReportViewModel {
    let Some(report) = reports.first() else {
        return ReportViewModel::default();
    };
    let played_sec = progress.played_sec;
    let lines = report.lines.iter().enumerate();
    let lines = lines.map(|(index, line)| (line_start_sec(index), line));
    let come_in = lines.take_while(|(start_sec, _)| played_sec >= *start_sec);
    let items = come_in.map(|(start_sec, line)| ReportLineItem {
        name_key: format!("report.{}", line.name),
        amount: counted_to(line.amount, played_sec - start_sec),
        record: line.record,
    });
    let score_sec = line_start_sec(report.lines.len());
    ReportViewModel {
        lines: items.collect(),
        score: counted_to(report.score, played_sec - score_sec),
        grade_key: format!("grade.{}", report.grade),
        score_shown: played_sec >= score_sec,
        grade_shown: is_grade_in(report, played_sec),
        grade_plays: progress.grade_plays,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<ReportProgress>();
    types.ui_actions::<ReportAction>();
    types.view_model(report_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, play_report)
        .after(turn_page);
}
