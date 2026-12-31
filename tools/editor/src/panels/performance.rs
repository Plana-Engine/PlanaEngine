//! The Performance page: the newest frames as a graph, what one of them spent its time on, and the slowest systems. It
//! shows the same measurements as the command `perf_inspect`.

use plana_core::heap_use;
use plana_core::json::Json;
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_runtime::runtime::{FrameTimes, TimedFrame, megabytes};
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::system::SystemStage;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::panel::{Panel, PanelAction};
use crate::shell_view::EditorReportItem;

const GRAPH: &str = "frame_graph";
const BAR_PITCH_PIXELS: f32 = 4.0;
const MOST_BARS: usize = 120;
const LISTED_SYSTEMS: usize = 10;
const LISTED_COMPONENTS: usize = 10;
const LISTED_MESHES: usize = 10;
const LISTED_FUNCTIONS: usize = 10;
/// Asking for the memory takes time of the frames that the page measures.
const MEMORY_INTERVAL_SEC: f64 = 1.0;

const METER_ROW: &str = "engine://editor/ui/report_rows/meter.ui.json";
const COLUMNS_ROW: &str = "engine://editor/ui/report_rows/columns.ui.json";
const BUTTON_ROW: &str = "engine://editor/ui/report_rows/button.ui.json";

/// One bar of the frame graph
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorBarItem {
    #[field(default = UiLength::Percent(0.0))]
    pub height: UiLength,
    #[field(default = StringId::new("editor_bar_fill"))]
    pub style: StringId,
}

/// What the Performance page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorProfiler {
    pub frame_bars: Vec<EditorBarItem>,
    pub rows: Vec<EditorReportItem>,
}

/// The graph stands still on the frames among which one was picked.
struct Pick {
    frame: u64,
    frames: FrameTimes,
}

#[derive(Default)]
pub struct Performance {
    /// `None` breaks down the slowest of the newest frames.
    pick: Option<Pick>,
    /// The frame that each bar shows.
    bar_frames: Vec<u64>,
    memory_rows: Vec<EditorReportItem>,
    next_memory_sec: f64,
}

fn line(text: String) -> EditorReportItem {
    EditorReportItem {
        label: text,
        ..EditorReportItem::default()
    }
}
fn muted(row: EditorReportItem) -> EditorReportItem {
    EditorReportItem {
        style: StringId::new("editor_muted"),
        ..row
    }
}
fn columns([first, second, third, fourth]: [String; 4]) -> EditorReportItem {
    EditorReportItem {
        template: COLUMNS_ROW.to_owned(),
        label: first,
        value: second,
        third,
        fourth,
        ..EditorReportItem::default()
    }
}
/// How much of the whole this is.
fn share(part: f64, whole: f64) -> UiLength {
    UiLength::Percent((part / whole * 1000.0).round().clamp(0.0, 1000.0) as f32 / 10.0)
}
fn show_ms(ms: f64) -> Json {
    format!("{ms:.2}").into()
}

fn describe_frames(cx: &EditorContext, frames: &FrameTimes, long_ms: f64) -> EditorReportItem {
    let times = || frames.recent().map(|frame| frame.wall_ms);
    let average_ms = times().sum::<f64>() / times().len().max(1) as f64;
    let per_sec = if average_ms > 0.0 {
        1000.0 / average_ms
    } else {
        0.0
    };
    let long_count = times().filter(|ms| *ms > long_ms).count();
    let values = [
        ("ms", show_ms(cx.runtime().frame_times().frames.last_ms)),
        ("fps", format!("{per_sec:.0}").into()),
        ("average", show_ms(average_ms)),
        ("p50", show_ms(frames.recent_percentile_ms(0.50))),
        ("p95", show_ms(frames.recent_percentile_ms(0.95))),
        ("p99", show_ms(frames.recent_percentile_ms(0.99))),
        ("long", long_count.into()),
    ];
    line(cx.text_with("editor.profiler.frame", values))
}

fn break_down(cx: &EditorContext, frame: &TimedFrame, title: &str) -> Vec<EditorReportItem> {
    let values = [
        ("frame", frame.number.into()),
        ("ms", show_ms(frame.wall_ms)),
        ("ticks", frame.ticks.into()),
    ];
    let mut rows = vec![line(cx.text_with(title, values))];
    for &(name, stage) in SystemStage::ALL {
        let ms = frame.stage_ms(stage);
        rows.push(EditorReportItem {
            template: METER_ROW.to_owned(),
            label: name.to_owned(),
            value: format!("{ms:.2} ms"),
            fill: share(ms, frame.wall_ms),
            ..EditorReportItem::default()
        });
    }
    rows.push(muted(line(cx.text("editor.profiler.slowest_systems"))));
    for (name, ms) in frame.slowest_systems.iter().flatten() {
        rows.push(line(format!("  {name} : {ms:.3} ms")));
    }
    if !frame.sections.is_empty() {
        rows.push(muted(line(cx.text("editor.profiler.sections"))));
    }
    for section in &frame.sections {
        let indent = "  ".repeat(section.depth as usize + 1);
        rows.push(line(format!(
            "{indent}{} : {:.3} ms",
            section.name, section.ms
        )));
    }
    rows
}

fn list_systems(cx: &EditorContext) -> Vec<EditorReportItem> {
    let mut rows = vec![muted(columns([
        cx.text("editor.profiler.system"),
        cx.text("editor.profiler.total_ms"),
        cx.text("editor.profiler.average_ms"),
        cx.text("editor.profiler.longest_ms"),
    ]))];
    let systems = cx.runtime().systems_by_total_time();
    for (system, timing) in systems.into_iter().take(LISTED_SYSTEMS) {
        rows.push(columns([
            system.name().to_owned(),
            format!("{:.1}", timing.total_ms),
            format!("{:.3}", timing.average_ms()),
            format!("{:.3}", timing.max_ms),
        ]));
    }
    rows
}

fn draw_graph(shown: &[&TimedFrame], picked: Option<u64>, long_ms: f64) -> Vec<EditorBarItem> {
    let times = shown.iter().map(|frame| frame.wall_ms);
    let highest_ms = times.fold(long_ms, f64::max);
    let bars = shown.iter().map(|frame| EditorBarItem {
        height: share(frame.wall_ms, highest_ms),
        style: StringId::new(if picked == Some(frame.number) {
            "editor_bar_picked"
        } else if frame.wall_ms > long_ms {
            "editor_bar_long"
        } else {
            "editor_bar_fill"
        }),
    });
    bars.collect()
}

fn list_gpu_passes(cx: &EditorContext) -> Vec<EditorReportItem> {
    let Some(times) = cx.runtime().gpu_times() else {
        return Vec::new();
    };
    let title = cx.text_with("editor.profiler.gpu", [("ms", show_ms(times.frame_ms))]);
    let mut rows = vec![muted(line(title))];
    for pass in &times.passes {
        rows.push(line(format!("  {} : {:.3} ms", pass.pass, pass.ms)));
    }
    rows
}

/// Who holds the memory of the process: by module, then by function.
fn list_heap(cx: &EditorContext) -> Vec<EditorReportItem> {
    let Some(heap) = heap_use::ask_for_report() else {
        return vec![muted(line(cx.text("editor.profiler.heap_begins")))];
    };
    let show_mb = |bytes: f64| format!("{:.1}", bytes / f64::from(1 << 20));
    let title = [("used", show_mb(heap.bytes as f64).into())];
    let mut rows = vec![
        muted(line(cx.text_with("editor.profiler.heap", title))),
        muted(columns([
            cx.text("editor.profiler.heap_owner"),
            "MB".to_owned(),
            cx.text("editor.profiler.heap_grown"),
            String::new(),
        ])),
    ];
    let parts = heap.parts.iter();
    let parts = parts.map(|part| (&part.name, part.bytes, part.grown_bytes));
    let users = heap.users.iter().take(LISTED_FUNCTIONS);
    let users = users.map(|user| (&user.function, user.bytes, user.grown_bytes));
    for (name, bytes, grown_bytes) in parts.chain(users) {
        rows.push(columns([
            name.clone(),
            show_mb(bytes as f64),
            show_mb(grown_bytes as f64),
            String::new(),
        ]));
    }
    rows
}

fn list_gpu_memory(cx: &EditorContext) -> Vec<EditorReportItem> {
    let Some(memory) = cx.runtime().gpu_memory() else {
        return Vec::new();
    };
    let show_mb = |bytes| format!("{:.1}", megabytes(bytes));
    let values = [
        ("used", show_mb(memory.used_bytes).into()),
        ("reserved", show_mb(memory.reserved_bytes).into()),
    ];
    let mut rows = vec![muted(line(
        cx.text_with("editor.profiler.gpu_memory", values),
    ))];
    for part in &memory.parts {
        rows.push(line(format!(
            "  {} : {} MB",
            part.name,
            show_mb(part.bytes)
        )));
    }
    rows
}

fn list_meshes(cx: &EditorContext) -> Vec<EditorReportItem> {
    let Some(renderer) = cx.runtime().renderer() else {
        return Vec::new();
    };
    let mut rows = vec![muted(line(cx.text("editor.profiler.mesh_buffers")))];
    for buffer in renderer.mesh_buffers() {
        let taken = buffer.used_bytes + buffer.gap_bytes;
        rows.push(EditorReportItem {
            template: METER_ROW.to_owned(),
            label: buffer.name.to_owned(),
            value: format!(
                "{:.1} / {:.0} MB",
                megabytes(taken),
                megabytes(buffer.limit_bytes)
            ),
            fill: share(taken as f64, buffer.limit_bytes as f64),
            ..EditorReportItem::default()
        });
    }
    rows.push(muted(columns([
        cx.text("editor.profiler.mesh"),
        cx.text("editor.profiler.vertices"),
        cx.text("editor.profiler.triangles"),
        "MB".to_owned(),
    ])));
    for mesh in renderer.largest_meshes(LISTED_MESHES) {
        rows.push(columns([
            mesh.path.text().to_owned(),
            mesh.vertices.to_string(),
            mesh.triangles.to_string(),
            format!("{:.1}", megabytes(mesh.bytes)),
        ]));
    }
    rows
}

/// Of the last second, in a multiplayer game.
fn list_sent(cx: &EditorContext) -> Vec<EditorReportItem> {
    let Some(sent) = cx.runtime().sent_traffic() else {
        return Vec::new();
    };
    let show_kb = |bytes: u64| format!("{:.1}", bytes as f64 / 1000.0);
    let title = [("kb", show_kb(sent.bytes).into())];
    let mut rows = vec![muted(line(cx.text_with("editor.profiler.sent", title)))];
    for component in sent.components.iter().take(LISTED_COMPONENTS) {
        let values = [
            ("name", component.name.into()),
            ("kb", show_kb(component.bytes()).into()),
            ("count", component.values.into()),
        ];
        rows.push(line(cx.text_with("editor.profiler.sent_component", values)));
    }
    rows
}

impl Performance {
    fn pick_frame(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let bar = asked.item().and_then(|bar| self.bar_frames.get(bar));
        let Some(&frame) = bar else { return };
        let frames = match self.pick.take() {
            Some(pick) => pick.frames,
            None => cx.runtime().frame_times().clone(),
        };
        self.pick = Some(Pick { frame, frames });
    }
}

impl Panel for Performance {
    const SCREEN: &'static str = "engine://editor/ui/panels/profiler.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorProfiler;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.frame_bar", Self::pick_frame),
        ("editor.report_button", |panel, _, _| panel.pick = None),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        // The bars would move away under the pointer before it lets go.
        let is_pressed = cx.shell.is_pointer_on(GRAPH) && cx.desk.is_pointer_down;
        let Some(graph) = cx.shell.find_node(GRAPH).filter(|_| !is_pressed) else {
            return;
        };
        cx.runtime().ask_for_details();
        let long_ms = cx.runtime().long_frame_ms();
        let picked = self.pick.as_ref().map(|pick| pick.frame);
        let frames = match &self.pick {
            Some(pick) => &pick.frames,
            None => cx.runtime().frame_times(),
        };
        let fitting = ((graph.size_pixels.x / BAR_PITCH_PIXELS) as usize).clamp(1, MOST_BARS);
        let skipped = frames.recent().len().saturating_sub(fitting);
        let shown: Vec<_> = frames.recent().skip(skipped).collect();
        let bars = draw_graph(&shown, picked, long_ms);
        self.bar_frames = shown.iter().map(|frame| frame.number).collect();

        let mut rows = vec![describe_frames(cx, frames, long_ms)];
        if let Some(frame) = frames.recent().find(|frame| picked == Some(frame.number)) {
            rows.push(EditorReportItem {
                template: BUTTON_ROW.to_owned(),
                label: cx.text("editor.profiler.show_slowest"),
                ..EditorReportItem::default()
            });
            rows.extend(break_down(cx, frame, "editor.profiler.picked_frame"));
        } else if let Some(frame) = frames.slowest_recent() {
            rows.extend(break_down(cx, frame, "editor.profiler.slowest_frame"));
        }
        rows.extend(list_sent(cx));
        rows.extend(list_systems(cx));
        rows.extend(list_gpu_passes(cx));
        if cx.desk.now_sec >= self.next_memory_sec {
            self.next_memory_sec = cx.desk.now_sec + MEMORY_INTERVAL_SEC;
            self.memory_rows = list_heap(cx);
            self.memory_rows.extend(list_gpu_memory(cx));
            self.memory_rows.extend(list_meshes(cx));
        }
        rows.extend_from_slice(&self.memory_rows);
        let view = cx.shell.view::<EditorProfiler>();
        view.frame_bars = bars;
        view.rows = rows;
    }
}
