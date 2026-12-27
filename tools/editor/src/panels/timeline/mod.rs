//! The Timeline page: transport buttons, a ruler that is dragged to move in time, a playhead and one track per thing
//! that happens over time. `source` says what the time belongs to: the played game, or a cutscene.

mod source;

use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::{Reflect, Resource};

use self::source::{Move, Seen, Track};
use crate::context::EditorContext;
use crate::panel::{Panel, PanelAction};

const MOMENT_ROW: &str = "engine://editor/ui/timeline_rows/moment.ui.json";
/// The height of a row in `engine://editor/ui/timeline_rows/track.ui.json` with its gap.
const TRACK_PITCH_PIXELS: f32 = 23.0;
/// How far a block sits below the top of its row.
const BLOCK_INSET_PIXELS: f32 = 3.0;
const WANTED_MARKS: f64 = 8.0;
const SMALLEST_WINDOW_SEC: f64 = 1.0;
/// How much of the shown time one step of the mouse wheel moves.
const WHEEL_STEP_WINDOWS: f64 = 0.1;

/// A track of the Timeline page, a mark of its ruler, or a block on a track
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorTimelineItem {
    /// The block's screen; empty = a stretch of time
    pub template: String,
    #[field(default = UiLength::Percent(0.0))]
    pub left: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub top: UiLength,
    #[field(default = UiLength::Percent(0.0))]
    pub width: UiLength,
    /// String key
    #[field(default = StringId::new("editor.icon.timeline"))]
    pub icon: StringId,
    pub label: String,
}

/// What the Timeline page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorTimeline {
    /// The place of the playhead on the ruler, 0 to 1
    pub fraction: f32,
    /// The line over the tracks
    #[field(default = UiLength::Percent(0.0))]
    pub playhead: UiLength,
    /// The time shown
    pub text: String,
    /// String key of the line beside the time
    #[field(default = StringId::new("editor.timeline.empty"))]
    pub note: StringId,
    #[field(default = StringId::new("editor.icon.play"))]
    pub play_icon: StringId,
    pub marks: Vec<EditorTimelineItem>,
    pub tracks: Vec<EditorTimelineItem>,
    /// The blocks of every track
    pub items: Vec<EditorTimelineItem>,
    /// The scroll bar under the tracks, of a timeline that is longer than what shows at once
    pub scroll_shown: bool,
    /// Where the shown time begins, 0 to 1
    pub scroll: f32,
    /// The button that looks through the camera of a cutscene
    pub camera_shown: bool,
    #[field(default = true)]
    pub camera_on: bool,
}

/// The part of the timeline that shows, in seconds.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
struct ShownTime {
    start: f64,
    length: f64,
}

impl ShownTime {
    fn end(self) -> f64 {
        self.start + self.length
    }
    fn contains(self, sec: f64) -> bool {
        (self.start..=self.end()).contains(&sec)
    }
    /// 0 at the left edge and 1 at the right one.
    fn place_of(self, sec: f64) -> f64 {
        (sec - self.start) / self.length
    }
}

#[derive(Default)]
pub struct Timeline {
    looks_around: bool,
    /// Where the pointer holds the ruler.
    dragged_sec: Option<f64>,
    /// Waits until the source has moved to the last one.
    pending_seek_sec: Option<f64>,
    seen: Seen,
    start_sec: f64,
    /// The time that the rows were written for.
    written: Option<ShownTime>,
}

fn percent(fraction: f64) -> UiLength {
    UiLength::Percent((fraction.clamp(0.0, 1.0) * 100.0) as f32)
}

/// The smallest round step with not many more marks than wanted.
fn ruler_step_sec(shown_sec: f64) -> f64 {
    const LONGEST: f64 = 300.0;
    const STEPS: [f64; 13] = [
        0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, LONGEST,
    ];
    let fits = |step: &f64| shown_sec / step <= WANTED_MARKS;
    STEPS
        .into_iter()
        .find(fits)
        .unwrap_or_else(|| LONGEST * (shown_sec / (LONGEST * WANTED_MARKS)).ceil())
}

fn list_marks(shown: ShownTime) -> Vec<EditorTimelineItem> {
    const ROUNDING: f64 = 1.0e-9;
    let step = ruler_step_sec(shown.length);
    let first = (shown.start / step - ROUNDING).ceil() as u64;
    let times = (first..).map(|mark| mark as f64 * step);
    let decimals = if step < 1.0 { 2 } else { 0 };
    times
        .take_while(|sec| *sec <= shown.end() + ROUNDING)
        .map(|sec| EditorTimelineItem {
            left: percent(shown.place_of(sec)),
            label: format!("{sec:.decimals$}"),
            ..EditorTimelineItem::default()
        })
        .collect()
}

/// The blocks inside the shown time, each moved down to the row of its track.
fn list_blocks(tracks: &[Track], shown: ShownTime) -> Vec<EditorTimelineItem> {
    let mut items = Vec::new();
    for (row, track) in tracks.iter().enumerate() {
        let top = row as f32 * TRACK_PITCH_PIXELS + BLOCK_INSET_PIXELS;
        for block in &track.blocks {
            if block.end_sec < shown.start || block.start_sec > shown.end() {
                continue;
            }
            let is_moment = block.end_sec <= block.start_sec;
            let start = block.start_sec.max(shown.start);
            let width = (block.end_sec.min(shown.end()) - start) / shown.length;
            items.push(EditorTimelineItem {
                template: if is_moment { MOMENT_ROW } else { "" }.to_owned(),
                left: percent(shown.place_of(start)),
                top: UiLength::Px(top),
                width: percent(if is_moment { 0.0 } else { width }),
                label: block.label.clone(),
                ..EditorTimelineItem::default()
            });
        }
    }
    items
}

impl Timeline {
    /// While a cutscene is shown, the 3D Viewport looks through its camera.
    pub fn follows_camera(&self) -> bool {
        !self.looks_around
    }

    fn shown_length_sec(&self) -> f64 {
        let whole = self.seen.length_sec.max(SMALLEST_WINDOW_SEC);
        self.seen.window_sec.unwrap_or(whole)
    }
    /// How far the shown time can be moved.
    fn scroll_range_sec(&self) -> f64 {
        (self.seen.length_sec - self.shown_length_sec()).max(0.0)
    }
    fn show_from(&mut self, start_sec: f64) {
        self.start_sec = start_sec.clamp(0.0, self.scroll_range_sec());
    }
    /// A few seconds for each step of the mouse wheel.
    pub(crate) fn scroll_by(&mut self, wheel_steps: f32) {
        let step = f64::from(wheel_steps) * WHEEL_STEP_WINDOWS * self.shown_length_sec();
        self.show_from(self.start_sec - step);
    }
    /// The pointer let go of the ruler.
    pub(crate) fn end_drag(&mut self) {
        self.dragged_sec = None;
    }

    fn follow(&mut self, now: Seen) {
        let has_moved = now.time_sec != self.seen.time_sec;
        if now.length_sec != self.seen.length_sec || now.tracks != self.seen.tracks {
            self.written = None;
        }
        self.seen = now;
        let length = self.shown_length_sec();
        let time = self.seen.time_sec;
        let shown = ShownTime {
            start: self.start_sec,
            length,
        };
        if self.seen.is_playing {
            self.start_sec = self.seen.length_sec - length;
        } else if has_moved && self.dragged_sec.is_none() && !shown.contains(time) {
            self.start_sec = time - length * 0.5;
        }
        self.show_from(self.start_sec);
    }

    fn show(&mut self, view: &mut EditorTimeline) {
        let shown = ShownTime {
            start: self.start_sec,
            length: self.shown_length_sec(),
        };
        let time_sec = self.dragged_sec.unwrap_or(self.seen.time_sec);
        let place = shown.place_of(time_sec);
        view.fraction = place.clamp(0.0, 1.0) as f32;
        view.playhead = if shown.contains(time_sec) {
            percent(place)
        } else {
            // Out of the area that is cut at its edges.
            UiLength::Percent(-100.0)
        };
        view.text = format!("{time_sec:.2} / {:.2} s", self.seen.length_sec);
        view.note = StringId::new(self.seen.note);
        view.play_icon = StringId::new(if self.seen.is_playing {
            "editor.icon.pause"
        } else {
            "editor.icon.play"
        });
        view.camera_shown = self.seen.has_camera;
        view.camera_on = self.follows_camera();
        let range = self.scroll_range_sec();
        view.scroll_shown = range > 0.0;
        view.scroll = if range > 0.0 {
            (self.start_sec / range) as f32
        } else {
            0.0
        };
        if self.written.replace(shown) == Some(shown) {
            return;
        }
        view.marks = list_marks(shown);
        let has_time = self.seen.length_sec > 0.0;
        let tracks = if has_time { &*self.seen.tracks } else { &[] };
        view.items = list_blocks(tracks, shown);
        let tracks = tracks.iter().map(|track| EditorTimelineItem {
            icon: StringId::new(track.icon),
            label: track.name.clone(),
            ..EditorTimelineItem::default()
        });
        view.tracks = tracks.collect();
    }

    fn drag_ruler(&mut self, _: &mut EditorContext, asked: &UiRequestedAction) {
        if let UiControlValue::Slider(place) = asked.value
            && self.seen.length_sec > 0.0
        {
            let place = f64::from(place.clamp(0.0, 1.0));
            let wanted = self.start_sec + place * self.shown_length_sec();
            self.dragged_sec = Some(wanted.min(self.seen.length_sec));
            self.pending_seek_sec = self.dragged_sec;
        }
    }
    fn drag_scroll_bar(&mut self, _: &mut EditorContext, asked: &UiRequestedAction) {
        if let UiControlValue::Slider(place) = asked.value {
            self.show_from(f64::from(place) * self.scroll_range_sec());
        }
    }
    fn toggle_camera(&mut self, _: &mut EditorContext, _: &UiRequestedAction) {
        self.looks_around = !self.looks_around;
    }
}

impl Panel for Timeline {
    const SCREEN: &'static str = "engine://editor/ui/panels/timeline.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorTimeline;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.timeline_scrub", Self::drag_ruler),
        ("editor.timeline_scroll", Self::drag_scroll_bar),
        ("editor.timeline_camera", Self::toggle_camera),
        ("editor.timeline_to_start", |_, cx, _| {
            cx.move_timeline(Move::ToStart);
        }),
        ("editor.timeline_step_back", |_, cx, _| {
            cx.move_timeline(Move::StepBack);
        }),
        ("editor.timeline_play", |_, cx, _| {
            cx.move_timeline(Move::PlayOrPause);
        }),
        ("editor.timeline_step_forward", |_, cx, _| {
            cx.move_timeline(Move::StepForward);
        }),
        ("editor.timeline_to_end", |_, cx, _| {
            cx.move_timeline(Move::ToEnd);
        }),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        self.follow(cx.read_timeline());
        self.show(cx.shell.view());
        // The scene follows the held pointer as fast as it can move.
        if !self.seen.is_busy
            && let Some(sec) = self.pending_seek_sec.take()
        {
            cx.move_timeline(Move::To(sec));
        }
    }
}
