//! The ViewModel of the workbench: what the keys and buttons do, and the values that are shown. The Model is `workbench`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::percent;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, ViewModel};

use super::ui_pages::{UiPages, turn_page};
use super::workbench::{BenchWork, Workbench};
use super::workbench_camera::PAGE;
use crate::input_action::InputAction;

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

fn apply_input(
    work: &mut BenchWork,
    bench: &mut Workbench,
    keys: &BenchKeys,
    actions: &Actions<WorkbenchAction>,
) {
    if keys.start_over {
        bench.start_over();
    }
    let count = bench.parts.len() as i64;
    work.select((i64::from(work.selected) + keys.step).rem_euclid(count) as u32);
    for action in actions.iter() {
        match action {
            WorkbenchAction::SelectPart(row) if (row.item as usize) < bench.parts.len() => {
                work.select(row.item);
            }
            WorkbenchAction::SelectPart(_) => {}
            WorkbenchAction::BuildPart => {
                work.build_by_click(bench);
            }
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
        apply_input(&mut work, bench, &keys, &actions);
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
    types.ui_actions::<WorkbenchAction>();
    types.view_model(workbench_view_model);
    types.view_model(bench_part_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_workbench)
        .after(turn_page);
}
