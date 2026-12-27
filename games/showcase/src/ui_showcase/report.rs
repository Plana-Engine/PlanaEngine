//! The results screen. Its lines come in one after another and count up, then the grade slams in. The amounts come
//! from the `Report` in the scene; a game fills it when its round ends.

use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::{Component, Reflect};

use super::ui_pages::{UiPages, turn_page};
use super::with_commas;

const REPORT_AGAIN: &str = "ui_showcase.report_again";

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

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

    /// UI showcase: a line of the results, as the screen shows it
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct ReportLineItem {
        pub name_key: String,
        pub amount: String,
        pub record: bool,
    }

    /// UI showcase: the results that have come in so far
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct Report {
        #[field(transient, read_only)]
        pub played_sec: f32,
        #[field(transient, read_only)]
        pub lines: Vec<ReportLineItem>,
        #[field(transient, read_only)]
        pub score: String,
        #[field(transient, read_only)]
        pub grade_key: String,
        #[field(transient, read_only)]
        pub score_shown: bool,
        #[field(transient, read_only)]
        pub grade_shown: bool,
        #[field(transient, read_only)]
        pub grade_plays: u32,
    }
}

impl Report {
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

fn update_report(
    actions: Messages<UiActionMessage>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    reports: Query<&Report>,
    mut shown: ResMut<shown::Report>,
) {
    let Some(report) = reports.first() else {
        return;
    };
    let mut actions = actions.iter();
    let starts_again = actions.any(|message| message.action.text() == REPORT_AGAIN);
    let is_playing = pages.shows("results") && pages.open_sec > 0.0 && !starts_again;
    shown.played_sec = if is_playing {
        shown.played_sec + time.delta_sec
    } else {
        0.0
    };

    shown.lines.clear();
    let mut start_sec = report.first_line_sec;
    for line in &report.lines {
        if shown.played_sec >= start_sec {
            let amount = report.counted_to(line.amount, shown.played_sec - start_sec);
            shown.lines.push(shown::ReportLineItem {
                name_key: format!("report.{}", line.name),
                amount,
                record: line.record,
            });
        }
        start_sec += report.line_sec;
    }
    shown.score_shown = shown.played_sec >= start_sec;
    shown.score = report.counted_to(report.score, shown.played_sec - start_sec);
    let is_grade_in = shown.played_sec >= start_sec + report.count_sec;
    if is_grade_in && !shown.grade_shown {
        shown.grade_plays += 1;
    }
    shown.grade_shown = is_grade_in;
    shown.grade_key = format!("grade.{}", report.grade);
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Report>();
    types.resource::<shown::Report>();
    types.ui_action(REPORT_AGAIN);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_report)
        .after(turn_page);
}
