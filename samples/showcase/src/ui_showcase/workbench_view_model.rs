//! The ViewModel of the workbench: which part is selected and how long the key is held, what the keys and buttons do, and
//! the values that are shown. The Model is `workbench`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::percent;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::ui_pages::{UiPages, turn_page};
use super::workbench::Workbench;
use crate::input_action::InputAction;

pub(super) const PAGE: &str = "workbench";

/// UI showcase: the chosen part and the work on it
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct BenchWork {
    /// Its place in the list of parts
    #[field(transient, read_only)]
    pub selected: u32,
    #[field(transient, read_only)]
    pub held_sec: f32,
    /// A click builds without holding
    #[field(transient, read_only)]
    pub building_by_click: bool,
    #[field(transient, read_only)]
    pub wait_for_release: bool,
    /// How often another part was selected
    #[field(transient, read_only)]
    pub selections: u32,
    /// How often a part was built
    #[field(transient, read_only)]
    pub builds: u32,
}

/// What the player does at the bench.
#[derive(Clone, Debug, UiActions)]
pub enum WorkbenchAction {
    SelectPart(UiRowPlace),
    BuildPart,
}

#[derive(Default)]
struct BenchKeys {
    step: i64,
    build_held: bool,
    start_over: bool,
}

impl BenchKeys {
    fn read(players: &Players, inputs: &PlayerInputs) -> Self {
        let mut keys = Self::default();
        for (_, player) in players.iter() {
            let input = inputs.for_player(player);
            let is_pressed = |action: InputAction| input.was_action_pressed(action);
            keys.step += i64::from(is_pressed(InputAction::NextItem));
            keys.step -= i64::from(is_pressed(InputAction::PreviousItem));
            keys.start_over |= is_pressed(InputAction::StartOver);
            keys.build_held |= input.is_action_down(InputAction::BuildPart);
        }
        keys
    }
}

impl BenchWork {
    fn select(&mut self, part: u32) {
        if part != self.selected {
            self.selected = part;
            self.selections += 1;
            self.building_by_click = false;
            self.held_sec = 0.0;
        }
    }

    fn apply_input(
        &mut self,
        bench: &mut Workbench,
        keys: &BenchKeys,
        actions: &Actions<WorkbenchAction>,
    ) {
        if keys.start_over {
            bench.start_over();
        }
        let count = bench.parts.len() as i64;
        self.select((i64::from(self.selected) + keys.step).rem_euclid(count) as u32);
        for action in actions.iter() {
            match action {
                WorkbenchAction::SelectPart(row) if (row.item as usize) < bench.parts.len() => {
                    self.select(row.item);
                }
                WorkbenchAction::SelectPart(_) => {}
                WorkbenchAction::BuildPart => {
                    self.building_by_click = bench.can_build(&bench.parts[self.selected as usize]);
                }
            }
        }
    }

    /// The key has to be let go between two parts, so one long hold never builds twice.
    fn build(&mut self, bench: &mut Workbench, is_held: bool, delta_sec: f32) {
        let part = &bench.parts[self.selected as usize];
        self.wait_for_release &= is_held;
        let is_building =
            bench.can_build(part) && !self.wait_for_release && (is_held || self.building_by_click);
        if !is_building {
            self.held_sec = 0.0;
            return;
        }
        self.held_sec += delta_sec;
        if self.held_sec >= bench.build_sec {
            bench.build(self.selected as usize);
            self.builds += 1;
            self.held_sec = 0.0;
            self.building_by_click = false;
            self.wait_for_release = is_held;
        }
    }
}

pub(super) fn use_workbench(
    actions: Actions<WorkbenchAction>,
    players: Players,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut benches: Query<&mut Workbench>,
    mut work: ResMut<BenchWork>,
) {
    let Some(bench) = benches.first_mut() else {
        return;
    };
    if bench.parts.is_empty() {
        return;
    }
    work.selected = work.selected.min(bench.parts.len() as u32 - 1);
    if pages.shows(PAGE) {
        let keys = BenchKeys::read(&players, &inputs);
        work.apply_input(bench, &keys, &actions);
        work.build(bench, keys.build_held, time.delta_sec);
    }
}

/// UI showcase: a part in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct BenchPartItem {
    pub name_key: String,
    pub cost: String,
    pub built: bool,
    pub for_sale: bool,
    pub selected: bool,
}

/// UI showcase: a value and what the chosen part adds
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct BenchStatItem {
    pub name_key: String,
    pub fill: String,
    pub after_fill: String,
    pub grows: bool,
}

/// UI showcase: the parts of the bench and what the lantern can do with those that are built
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct WorkbenchViewModel {
    pub parts: Vec<BenchPartItem>,
    pub stats: Vec<BenchStatItem>,
    pub scrap: u32,
    /// Goes up with every selection, to play a clip again
    pub selections: u32,
    /// Goes up with every part that is built
    pub builds: u32,
}

/// UI showcase: the part that is selected
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct BenchPartViewModel {
    pub name_key: String,
    pub note_key: String,
    pub cost: String,
    pub can_build: bool,
    pub built: bool,
    pub short: bool,
    /// How much of the build time the key has been held
    pub held_ratio: f32,
}

fn workbench_view_model(benches: Query<&Workbench>, work: Res<BenchWork>) -> WorkbenchViewModel {
    let Some(bench) = benches.first() else {
        return WorkbenchViewModel::default();
    };
    let chosen = bench.parts.get(work.selected as usize);
    let parts = (0..).zip(&bench.parts).map(|(index, part)| BenchPartItem {
        name_key: format!("bench.{}", part.name),
        cost: part.cost.to_string(),
        built: part.built,
        for_sale: !part.built,
        selected: index == work.selected,
    });
    let stats = bench.stats.iter().map(|stat| {
        let now = bench.value_now(stat);
        let raising = chosen.filter(|part| !part.built && part.stat == stat.name);
        BenchStatItem {
            name_key: format!("stat.{}", stat.name),
            fill: percent(now),
            after_fill: percent(now + raising.map_or(0.0, |part| part.amount)),
            grows: raising.is_some(),
        }
    });
    WorkbenchViewModel {
        parts: parts.collect(),
        stats: stats.collect(),
        scrap: bench.scrap,
        selections: work.selections,
        builds: work.builds,
    }
}

fn bench_part_view_model(benches: Query<&Workbench>, work: Res<BenchWork>) -> BenchPartViewModel {
    let Some(bench) = benches.first() else {
        return BenchPartViewModel::default();
    };
    let Some(part) = bench.parts.get(work.selected as usize) else {
        return BenchPartViewModel::default();
    };
    let can_build = bench.can_build(part);
    BenchPartViewModel {
        name_key: format!("bench.{}", part.name),
        note_key: format!("bench.{}.note", part.name),
        cost: part.cost.to_string(),
        can_build,
        built: part.built,
        short: !part.built && !can_build,
        held_ratio: (work.held_sec / bench.build_sec.max(0.01)).min(1.0),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<BenchWork>();
    types.ui_actions::<WorkbenchAction>();
    types.view_model(workbench_view_model);
    types.view_model(bench_part_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_workbench)
        .after(turn_page);
}
