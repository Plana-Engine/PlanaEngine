//! A split-flap board. Each cell turns through its own row of texts, one flap at a time, until it shows what the board
//! wants. The board is worked out from how long the page has been open, so no cell keeps a state.

use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use super::ui_pages::{UiPages, turn_page};

const DIGIT_FLAPS: u32 = 10;

/// UI showcase: an event on the board
#[derive(Clone, Debug, Reflect, Component)]
pub struct ScheduledEvent {
    pub order: u32,
    /// Four digits
    pub time: String,
    /// Its text is the key event.<Event>
    pub event: StringId,
    pub channel: u32,
    /// Its text is the key remark.<Remark>
    pub remark: StringId,
}

/// UI showcase: how the split-flap board turns
#[derive(Clone, Debug, Reflect, Component)]
pub struct ScheduleBoard {
    #[field(default = 1)]
    pub rows: u32,
    /// One flap
    #[field(default = 0.1)]
    pub flap_sec: f32,
    /// How much later each row starts
    pub row_delay_sec: f32,
    /// Until the first event leaves and the others move up
    #[field(default = 10.0)]
    pub stay_sec: f32,
    /// In the order their flaps hang
    pub events: Vec<StringId>,
    pub remarks: Vec<StringId>,
}

/// UI showcase: a cell of the board
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct FlapItem {
    pub key: String,
    /// The arg {digit} of its text
    pub digit: String,
    /// The falling flap: full, flat, full
    #[field(default = Vec2::splat(1.0))]
    pub flap_scale: Vec2,
}

/// UI showcase: a row of the board
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ScheduleItem {
    pub digits: Vec<FlapItem>,
    pub event: Vec<FlapItem>,
    pub channel: Vec<FlapItem>,
    pub remark: Vec<FlapItem>,
}

/// UI showcase: the board as it hangs now
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Schedule {
    #[field(transient, read_only)]
    pub rows: Vec<ScheduleItem>,
}

/// Which flap a cell with `count` flaps shows and how it is squeezed, `sec` after it started to fall from `from` to
/// `to`. The flaps always fall forward.
fn turn_flaps(from: u32, to: u32, count: u32, sec: f32, flap_sec: f32) -> (u32, Vec2) {
    let (from, to) = (from % count, to % count);
    let steps = (to + count - from) % count;
    let fallen = if flap_sec > 0.0 {
        sec.max(0.0) / flap_sec
    } else {
        steps as f32
    };
    if fallen >= steps as f32 {
        return (to, Vec2::splat(1.0));
    }
    let part = fallen.fract();
    let shown = (from + fallen as u32 + u32::from(part >= 0.5)) % count;
    (shown, Vec2::new(1.0, (1.0 - 2.0 * part).abs()))
}

/// A row on its way from one event to the next.
struct RowTurn<'a> {
    board: &'a ScheduleBoard,
    before: &'a ScheduledEvent,
    now: &'a ScheduledEvent,
    sec: f32,
}

impl RowTurn<'_> {
    fn digit(&self, from: u32, to: u32) -> FlapItem {
        let (shown, flap_scale) = turn_flaps(from, to, DIGIT_FLAPS, self.sec, self.board.flap_sec);
        FlapItem {
            key: "board.digit".into(),
            digit: shown.to_string(),
            flap_scale,
        }
    }

    fn word(&self, prefix: &str, words: &[StringId], from: StringId, to: StringId) -> FlapItem {
        let place = |name| words.iter().position(|&word| word == name).unwrap_or(0) as u32;
        let count = words.len() as u32;
        let (shown, flap_scale) =
            turn_flaps(place(from), place(to), count, self.sec, self.board.flap_sec);
        FlapItem {
            key: format!("{prefix}.{}", words[shown as usize]),
            digit: String::new(),
            flap_scale,
        }
    }

    fn row(&self) -> ScheduleItem {
        let (board, before, now) = (self.board, self.before, self.now);
        let digit = |letter: char| letter.to_digit(DIGIT_FLAPS).unwrap_or(0);
        let digits = before.time.chars().zip(now.time.chars());
        ScheduleItem {
            digits: digits
                .map(|(from, to)| self.digit(digit(from), digit(to)))
                .collect(),
            event: vec![self.word("event", &board.events, before.event, now.event)],
            channel: vec![self.digit(before.channel, now.channel)],
            remark: vec![self.word("remark", &board.remarks, before.remark, now.remark)],
        }
    }
}

fn update_schedule(
    pages: Res<UiPages>,
    boards: Query<&ScheduleBoard>,
    events: Query<&ScheduledEvent>,
    mut shown: ResMut<Schedule>,
) {
    let Some(board) = boards.first() else {
        return;
    };
    if !pages.shows("schedule") {
        return;
    }
    let mut events: Vec<_> = events.iter().collect();
    events.sort_by_key(|event| event.order);
    shown.rows.clear();
    if events.is_empty()
        || board.events.is_empty()
        || board.remarks.is_empty()
        || board.stay_sec <= 0.0
    {
        return;
    }
    let turns = (pages.open_sec / board.stay_sec).floor();
    let gone = turns as usize;
    let turn_sec = pages.open_sec - turns * board.stay_sec;
    for row in 0..board.rows {
        let place = row as usize + gone;
        let turn = RowTurn {
            board,
            before: events[(place + events.len() - 1) % events.len()],
            now: events[place % events.len()],
            sec: turn_sec - row as f32 * board.row_delay_sec,
        };
        shown.rows.push(turn.row());
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScheduledEvent>();
    types.component::<ScheduleBoard>();
    types.resource::<Schedule>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_schedule)
        .after(turn_page);
}
