//! The results screen. Its lines come in one after another and count up, then the grade slams in. The amounts come
//! from the `Report` in the scene; a game fills it when its round ends.

use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::with_commas;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource, ViewModel};

use super::ui_pages::{UiPages, turn_page};

/// UI showcase: a line of the results
#[derive(Clone, Debug, Reflect)]
pub struct ReportLine {
    /// Its text is the key report.<Name>
    pub name: StringId,
    pub amount: u32,
    pub record: bool,
}

/// UI showcase: the results of a round and how they come in
#[derive(Clone, Debug, Reflect, Component)]
pub struct Report {
    pub lines: Vec<ReportLine>,
    pub score: u32,
    /// Its text is the key grade.<Grade>
    pub grade: StringId,
    /// When the first line comes in
    pub first_line_sec: f32,
    /// Between two lines
    #[field(default = 0.3)]
    pub line_sec: f32,
    /// How long a number counts up
    #[field(default = 0.6)]
    pub count_sec: f32,
}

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

impl Report {
    /// When the score comes in, after the last line.
    fn score_sec(&self) -> f32 {
        let lines = self.lines.iter();
        lines.fold(self.first_line_sec, |start_sec, _| {
            start_sec + self.line_sec
        })
    }
    fn is_grade_in(&self, played_sec: f32) -> bool {
        played_sec >= self.score_sec() + self.count_sec
    }

    /// The number as it counts up, `sec` after it came in.
    fn counted_to(&self, amount: u32, sec: f32) -> String {
        let part = if self.count_sec > 0.0 {
            (sec / self.count_sec).clamp(0.0, 1.0)
        } else {
            1.0
        };
        let eased = 1.0 - (1.0 - part) * (1.0 - part);
        with_commas((amount as f32 * eased).round() as u32)
    }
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
    let is_playing = pages.shows("results") && pages.open_sec > 0.0 && !starts_again;
    let was_grade_in = report.is_grade_in(progress.played_sec);
    progress.played_sec = if is_playing {
        progress.played_sec + time.delta_sec
    } else {
        0.0
    };
    if !was_grade_in && report.is_grade_in(progress.played_sec) {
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

fn view_report(reports: Query<&Report>, progress: Res<ReportProgress>) -> ReportViewModel {
    let Some(report) = reports.first() else {
        return ReportViewModel::default();
    };
    let played_sec = progress.played_sec;
    let mut lines = Vec::new();
    let mut start_sec = report.first_line_sec;
    for line in &report.lines {
        if played_sec >= start_sec {
            lines.push(ReportLineItem {
                name_key: format!("report.{}", line.name),
                amount: report.counted_to(line.amount, played_sec - start_sec),
                record: line.record,
            });
        }
        start_sec += report.line_sec;
    }
    ReportViewModel {
        lines,
        score: report.counted_to(report.score, played_sec - start_sec),
        grade_key: format!("grade.{}", report.grade),
        score_shown: played_sec >= start_sec,
        grade_shown: report.is_grade_in(played_sec),
        grade_plays: progress.grade_plays,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Report>();
    types.resource::<ReportProgress>();
    types.ui_actions::<ReportAction>();
    types.view_model(view_report);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, play_report)
        .after(turn_page);
}
