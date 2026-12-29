//! Improving a thing on a bench, part by part. The camera moves to the part that is chosen, holding the build key fills
//! a ring, and every part built makes the light of the thing itself stronger. `workbench_view` makes what the screen
//! shows, `workbench_stage` moves the camera and the light.

use plana_core::angle::Degrees;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use super::ui_pages::{UiPages, turn_page};
use crate::input_action::InputAction;

pub(super) const PAGE: &str = "workbench";

/// UI showcase: a value of the thing on the bench
#[derive(Clone, Debug, Reflect)]
pub struct BenchStat {
    /// Its text is the key stat.<Name>
    pub name: StringId,
    /// Without any part, 0 to 1
    pub value: f32,
}

/// UI showcase: a part that can be built
#[derive(Clone, Debug, Reflect)]
pub struct BenchPart {
    /// Its texts are the keys bench.<Name> and bench.<Name>.note
    pub name: StringId,
    /// In scrap
    pub cost: u32,
    pub stat: StringId,
    /// Added to the value
    pub amount: f32,
    /// How much stronger the light gets
    #[field(default = 1.0)]
    pub light_scale: f32,
    /// Where the camera looks, over the origin of the thing
    pub height_m: f32,
    #[field(default = 1.0)]
    pub distance_m: f32,
    pub yaw: Degrees,
    pub pitch: Degrees,
    pub built: bool,
}

/// UI showcase: a thing on the bench and the parts it can get
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Workbench {
    pub scrap: u32,
    /// How long the key is held
    #[field(default = 1.0)]
    pub build_sec: f32,
    pub stats: Vec<BenchStat>,
    pub parts: Vec<BenchPart>,
}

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

impl Workbench {
    pub(super) fn can_build(&self, part: &BenchPart) -> bool {
        !part.built && self.scrap >= part.cost
    }

    fn start_over(&mut self) {
        for part in &mut self.parts {
            if std::mem::take(&mut part.built) {
                self.scrap += part.cost;
            }
        }
    }

    pub(super) fn value_now(&self, stat: &BenchStat) -> f32 {
        let built = self.parts.iter().filter(|part| part.built);
        let added = built.filter(|part| part.stat == stat.name);
        added.fold(stat.value, |value, part| value + part.amount)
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
            let part = &mut bench.parts[self.selected as usize];
            part.built = true;
            bench.scrap -= part.cost;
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

pub fn register_types(types: &mut GameTypes) {
    types.component::<Workbench>();
    types.resource::<BenchWork>();
    types.ui_actions::<WorkbenchAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_workbench)
        .after(turn_page);
}
