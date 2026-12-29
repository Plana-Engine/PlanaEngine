//! What the players did in every tick of a play: enough to play it again.

use std::collections::BTreeMap;

use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::reader::{FromJson, JsonObjectReader, read_object};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_gameplay::player::{MAX_PLAYER_SLOTS, PlayerInputs};
use plana_gameplay::save_game::LATEST_TICK;
use plana_world::input::actions::{ActionState, PointerState, ResolvedInputActions};

const TICK_TIME_TOLERANCE_SEC: f64 = 1.0e-9;

/// While an action was held; `start_sec` equals `end_sec` for a press.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ActionSpan {
    pub action: StringId,
    pub start_sec: f64,
    pub end_sec: f64,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct LoggedTick {
    pub delta_sec: f64,
    pub actions: ResolvedInputActions,
}

/// Ticks in a row with the same input.
#[derive(Clone, Debug)]
struct Run {
    tick: LoggedTick,
    first_tick: u64,
    count: u64,
}

impl Run {
    fn length_sec(&self) -> f64 {
        self.count as f64 * self.tick.delta_sec
    }
    fn is_moving(&self) -> bool {
        self.tick.delta_sec > 0.0
    }
}

/// The input of one player, tick by tick.
#[derive(Clone, Debug, Default)]
pub struct InputLog {
    runs: Vec<Run>,
    tick_count: u64,
    moving_tick_count: u64,
    /// Ticks of a pause take no game time and do not count.
    max_moving_ticks: Option<u64>,
}

/// JSON has no -0, so a game that read one would play differently from its replay.
pub fn clear_negative_zeros(actions: &mut ResolvedInputActions) {
    // -0 + 0 is 0, and every other number stays the same.
    actions.axes.values_mut().for_each(|value| *value += 0.0);
    let axes_2d = actions.axes_2d.values_mut();
    axes_2d.for_each(|value| *value += Vec2::ZERO);
    if let Some(pointer) = &mut actions.pointer {
        pointer.pixels += Vec2::ZERO;
        pointer.ray_origin.x += 0.0;
        pointer.ray_origin.y += 0.0;
        pointer.ray_origin.z += 0.0;
        pointer.ray_direction += Vec3::ZERO;
    }
}

/// As the log keeps it: without what a replay does not repeat, so that equal input compares equal.
fn to_logged(actions: &ResolvedInputActions) -> ResolvedInputActions {
    let mut logged = actions.clone();
    clear_negative_zeros(&mut logged);
    logged.known_names = None;
    logged
        .actions
        .retain(|_, state| *state != ActionState::default());
    logged
}

impl InputLog {
    pub fn with_limit(max_moving_ticks: u64) -> Self {
        Self {
            max_moving_ticks: Some(max_moving_ticks),
            ..Self::default()
        }
    }

    pub fn tick_count(&self) -> u64 {
        self.tick_count
    }
    pub fn is_empty(&self) -> bool {
        self.tick_count == 0
    }
    pub fn is_full(&self) -> bool {
        self.max_moving_ticks
            .is_some_and(|most| self.moving_tick_count >= most)
    }

    /// False when the log is full and leaves the tick out.
    pub fn append(&mut self, actions: &ResolvedInputActions, delta_sec: f64) -> bool {
        if self.is_full() {
            return false;
        }
        let tick = LoggedTick {
            delta_sec,
            actions: to_logged(actions),
        };
        match self.runs.last_mut() {
            Some(run) if run.tick == tick => run.count += 1,
            _ => self.runs.push(Run {
                tick,
                first_tick: self.tick_count,
                count: 1,
            }),
        }
        self.tick_count += 1;
        self.moving_tick_count += u64::from(delta_sec > 0.0);
        true
    }

    /// Drops every tick from `ticks` on, as if the log had stopped there.
    pub fn keep_first(&mut self, ticks: u64) {
        self.tick_count = self.tick_count.min(ticks);
        self.runs.retain(|run| run.first_tick < self.tick_count);
        if let Some(last) = self.runs.last_mut() {
            last.count = self.tick_count - last.first_tick;
        }
        let moving = self.runs.iter().filter(|run| run.is_moving());
        self.moving_tick_count = moving.map(|run| run.count).sum();
    }

    /// `None` past the end.
    pub fn tick(&self, index: u64) -> Option<&LoggedTick> {
        if index >= self.tick_count {
            return None;
        }
        let after = self.runs.partition_point(|run| run.first_tick <= index);
        Some(&self.runs[after - 1].tick)
    }

    pub fn time_sec(&self, ticks: u64) -> f64 {
        self.runs
            .iter()
            .take_while(|run| run.first_tick < ticks)
            .map(|run| run.count.min(ticks - run.first_tick) as f64 * run.tick.delta_sec)
            .sum()
    }
    pub fn length_sec(&self) -> f64 {
        self.time_sec(self.tick_count)
    }

    /// How many ticks it takes until the game time is reached.
    pub fn count_ticks_until(&self, time_sec: f64) -> u64 {
        let mut elapsed_sec = 0.0;
        for run in &self.runs {
            if elapsed_sec >= time_sec - TICK_TIME_TOLERANCE_SEC {
                return run.first_tick;
            }
            if run.is_moving() {
                let left_sec = time_sec - elapsed_sec - TICK_TIME_TOLERANCE_SEC;
                let needed = (left_sec / run.tick.delta_sec).ceil();
                if needed <= run.count as f64 {
                    return run.first_tick + needed.max(1.0) as u64;
                }
            }
            elapsed_sec += run.length_sec();
        }
        self.tick_count
    }

    /// The end of the tick before a time, without the ticks of a pause, in which no time passes.
    pub fn previous_tick_sec(&self, time_sec: f64) -> f64 {
        let latest_sec = time_sec - TICK_TIME_TOLERANCE_SEC;
        let mut start_sec = 0.0;
        let mut previous_sec = 0.0;
        for run in self.runs.iter().filter(|run| run.is_moving()) {
            if start_sec >= latest_sec {
                break;
            }
            let ticks = ((latest_sec - start_sec) / run.tick.delta_sec).ceil() - 1.0;
            previous_sec = start_sec + ticks.min(run.count as f64) * run.tick.delta_sec;
            start_sec += run.length_sec();
        }
        previous_sec
    }

    pub fn next_tick_sec(&self, time_sec: f64) -> Option<f64> {
        let earliest_sec = time_sec + TICK_TIME_TOLERANCE_SEC;
        let mut start_sec = 0.0;
        for run in self.runs.iter().filter(|run| run.is_moving()) {
            let end_sec = start_sec + run.length_sec();
            if end_sec > earliest_sec {
                let passed = ((earliest_sec - start_sec).max(0.0) / run.tick.delta_sec).floor();
                return Some(start_sec + (passed + 1.0) * run.tick.delta_sec);
            }
            start_sec = end_sec;
        }
        None
    }

    /// A 2D axis counts as an action that is held while it is not zero.
    pub fn list_action_spans(&self) -> Vec<ActionSpan> {
        let mut spans: Vec<ActionSpan> = Vec::new();
        let mut held_before: BTreeMap<StringId, usize> = BTreeMap::new();
        let mut start_sec = 0.0;
        for run in &self.runs {
            let end_sec = start_sec + run.length_sec();
            let actions = &run.tick.actions;
            let down = names_with(actions, |state| state.down);
            let pushed = actions.axes_2d.iter();
            let pushed = pushed.filter(|(_, value)| **value != Vec2::ZERO);
            let pushed = pushed.map(|(axis, _)| *axis);
            let mut held = BTreeMap::new();
            for action in down.into_iter().chain(pushed) {
                let span = held_before.get(&action).copied().unwrap_or_else(|| {
                    spans.push(ActionSpan {
                        action,
                        start_sec,
                        end_sec,
                    });
                    spans.len() - 1
                });
                spans[span].end_sec = end_sec;
                held.insert(action, span);
            }
            held_before = held;
            for action in names_with(actions, |state| state.pressed) {
                spans.push(ActionSpan {
                    action,
                    start_sec,
                    end_sec: start_sec,
                });
            }
            start_sec = end_sec;
        }
        spans
    }

    /// A tick of another length than `usual_delta_sec` says so.
    pub fn to_json(&self, usual_delta_sec: f64) -> Json {
        let run_to_json = |run: &Run| {
            let mut entry = actions_to_json(&run.tick.actions);
            entry.set("count", run.count);
            if run.tick.delta_sec != usual_delta_sec {
                entry.set("sim_delta_sec", run.tick.delta_sec);
            }
            entry
        };
        Json::Array(self.runs.iter().map(run_to_json).collect())
    }

    pub fn from_json(ticks: &Json, usual_delta_sec: f64) -> Result<Self> {
        let Json::Array(entries) = ticks else {
            bail!("ticks: must be an array");
        };
        let mut log = Self::default();
        for (index, entry) in entries.iter().enumerate() {
            let (tick, count) = read_object(entry, format!("ticks[{index}]"), |entry| {
                let count: u64 = entry.required("count")?;
                if count == 0 {
                    return Err(entry.error("count", "must be at least 1"));
                }
                if count > LATEST_TICK - log.tick_count {
                    let expected = format!("must end by tick {LATEST_TICK}");
                    return Err(entry.error("count", expected));
                }
                let delta_sec = entry.get_or("sim_delta_sec", usual_delta_sec)?;
                if delta_sec < 0.0 {
                    return Err(entry.error("sim_delta_sec", "must be 0 or more"));
                }
                let actions = to_logged(&read_actions(entry)?);
                Ok((LoggedTick { delta_sec, actions }, count))
            })?;
            log.runs.push(Run {
                tick,
                first_tick: log.tick_count,
                count,
            });
            log.tick_count += count;
        }
        Ok(log)
    }
}

fn names_with(actions: &ResolvedInputActions, is: fn(&ActionState) -> bool) -> Vec<StringId> {
    let names = actions.actions.iter().filter(|(_, state)| is(state));
    let mut names: Vec<_> = names.map(|(name, _)| *name).collect();
    names.sort_unstable_by_key(|name| name.text());
    names
}

fn field(value: &impl FieldValue) -> Json {
    value.to_json(FieldFilter::All)
}

/// Only what differs from no input.
fn actions_to_json(actions: &ResolvedInputActions) -> Json {
    let idle = ResolvedInputActions::default();
    let mut entry = Json::object();
    if actions.active_context != idle.active_context {
        entry.set("context", actions.active_context.text());
    }
    if actions.ui_overlay_active {
        entry.set("ui_overlay", true);
    }
    if !actions.window_focused {
        entry.set("window_focused", false);
    }
    let named: [(&str, fn(&ActionState) -> bool); 3] = [
        ("down", |state| state.down),
        ("pressed", |state| state.pressed),
        ("released", |state| state.released),
    ];
    for (key, is) in named {
        let names = names_with(actions, is).into_iter().map(StringId::text);
        if names.len() > 0 {
            entry.set(key, names.collect::<Vec<_>>());
        }
    }
    if let Some(pointer) = &actions.pointer {
        let mut json = json_object! {
            "pixels": field(&pointer.pixels),
            "ray_origin": field(&pointer.ray_origin),
            "ray_direction": field(&pointer.ray_direction),
        };
        if pointer.over_ui {
            json.set("over_ui", true);
        }
        entry.set("pointer", json);
    }
    if !actions.axes.is_empty() {
        let axes = actions.axes.iter();
        let axes = axes.map(|(name, value)| (name.text().to_owned(), Json::from(*value)));
        entry.set("axes", Json::Object(axes.collect()));
    }
    if !actions.axes_2d.is_empty() {
        let axes = actions.axes_2d.iter();
        let axes = axes.map(|(name, value)| (name.text().to_owned(), field(value)));
        entry.set("axes_2d", Json::Object(axes.collect()));
    }
    entry
}

fn read_actions(entry: &JsonObjectReader) -> Result<ResolvedInputActions> {
    let idle = ResolvedInputActions::default();
    let mut actions: BTreeMap<StringId, ActionState> = BTreeMap::new();
    let mut read_names = |key: &str, set: fn(&mut ActionState)| -> Result<()> {
        for name in entry.get_or_default::<Vec<String>>(key)? {
            set(actions.entry(StringId::new(&name)).or_default());
        }
        Ok(())
    };
    read_names("down", |state| state.down = true)?;
    read_names("pressed", |state| state.pressed = true)?;
    read_names("released", |state| state.released = true)?;
    let context = entry.get::<String>("context")?;
    fn read_axes<T: FromJson>(
        entry: &JsonObjectReader,
        key: &str,
    ) -> Result<BTreeMap<StringId, T>> {
        let axes = entry.object(key, |axes| {
            axes.keys()
                .map(|name| Ok((StringId::new(name), axes.required(name)?)))
                .collect::<Result<BTreeMap<_, _>>>()
        })?;
        Ok(axes.unwrap_or_default())
    }
    Ok(ResolvedInputActions {
        active_context: context.map_or(idle.active_context, |name| StringId::new(&name)),
        ui_overlay_active: entry.get_or_default("ui_overlay")?,
        window_focused: entry.get_or("window_focused", idle.window_focused)?,
        actions,
        axes: read_axes(entry, "axes")?,
        axes_2d: read_axes(entry, "axes_2d")?,
        pointer: entry.object("pointer", read_pointer)?,
        known_names: None,
    })
}

fn read_pointer(pointer: &JsonObjectReader) -> Result<PointerState> {
    let Some(ray_origin) = pointer.find("ray_origin") else {
        return Err(pointer.error("ray_origin", "is required"));
    };
    Ok(PointerState {
        pixels: pointer.required("pixels")?,
        ray_origin: <WorldPosition as FieldValue>::from_json(ray_origin, FieldFilter::All)
            .map_err(|error| pointer.error("ray_origin", error))?,
        ray_direction: pointer.required("ray_direction")?,
        over_ui: pointer.get_or_default("over_ui")?,
    })
}

/// The players after the first one, whose input is another list in a replay file.
#[derive(Clone, Debug, Default)]
pub struct OtherPlayersLog([InputLog; MAX_PLAYER_SLOTS - 1]);

impl OtherPlayersLog {
    pub fn append(&mut self, inputs: &PlayerInputs, delta_sec: f64) {
        for (log, actions) in self.0.iter_mut().zip(&inputs.slots[1..]) {
            log.append(actions, delta_sec);
        }
    }
    pub fn keep_first(&mut self, ticks: u64) {
        self.0.iter_mut().for_each(|log| log.keep_first(ticks));
    }
    /// The input of players 1 and up.
    pub fn tick(&self, index: u64) -> impl Iterator<Item = ResolvedInputActions> {
        self.0.iter().map(move |log| {
            let tick = log.tick(index);
            tick.map(|tick| tick.actions.clone()).unwrap_or_default()
        })
    }

    pub fn to_json(&self, usual_delta_sec: f64) -> Json {
        let logs = self.0.iter();
        Json::Array(logs.map(|log| log.to_json(usual_delta_sec)).collect())
    }
    pub fn from_json(players: &Json, usual_delta_sec: f64) -> Result<Self> {
        let wrong_shape = || {
            let count = MAX_PLAYER_SLOTS - 1;
            Error::invalid(format!(
                "other_player_ticks: must be an array of {count} tick lists"
            ))
        };
        let read = |(index, log): (usize, &Json)| {
            InputLog::from_json(log, usual_delta_sec)
                .context(format!("other_player_ticks[{index}]"))
        };
        let Json::Array(players) = players else {
            return Err(wrong_shape());
        };
        let logs: Vec<_> = players
            .iter()
            .enumerate()
            .map(read)
            .collect::<Result<_>>()?;
        Ok(Self(logs.try_into().ok().ok_or_else(wrong_shape)?))
    }
}
