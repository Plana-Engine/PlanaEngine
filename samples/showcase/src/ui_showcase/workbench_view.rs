//! What the workbench's screen shows. Its rules are in `workbench`.

use plana_gameplay::game::GameTypes;
use plana_gameplay::view_text::percent;
use plana_world::query::Query;
use plana_world::world::params::Res;
use plana_world::{Reflect, ViewModel};

use super::workbench::{BenchWork, Workbench};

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

fn view_workbench(benches: Query<&Workbench>, work: Res<BenchWork>) -> WorkbenchViewModel {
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

fn view_bench_part(benches: Query<&Workbench>, work: Res<BenchWork>) -> BenchPartViewModel {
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
    types.view_model(view_workbench);
    types.view_model(view_bench_part);
}
