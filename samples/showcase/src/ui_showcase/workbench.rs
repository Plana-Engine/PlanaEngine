//! Improving a thing on a bench, part by part. The camera moves to the part that is chosen, holding the build key fills
//! a ring, and every part built makes the light of the thing itself stronger.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Quat, Vec3, smoothing_blend};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::percent;
use plana_world::components::{Camera, DepthOfField, PointLight, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource, ViewModel};

use super::scan::update_scan;
use super::ui_pages::{UiPages, turn_page};
use crate::input_action::InputAction;

const PAGE: &str = "workbench";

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

/// UI showcase: a light that grows with the parts that are built
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(PointLight))]
pub struct BenchLight {
    /// Without any part
    pub intensity_lm: f32,
    #[field(default = 2.0)]
    pub follow_per_sec: f32,
}

/// UI showcase: a camera that moves to the chosen part
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct BenchCamera {
    /// How far right of the middle the part is, for each meter of distance
    pub side_ratio: f32,
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    /// The first time it does not travel
    pub placed: bool,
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
    fn can_build(&self, part: &BenchPart) -> bool {
        !part.built && self.scrap >= part.cost
    }

    fn start_over(&mut self) {
        for part in &mut self.parts {
            if std::mem::take(&mut part.built) {
                self.scrap += part.cost;
            }
        }
    }

    fn value_now(&self, stat: &BenchStat) -> f32 {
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

fn use_workbench(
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

fn light_bench(
    time: Res<FixedTime>,
    benches: Query<&Workbench>,
    mut lights: Query<(&BenchLight, &mut PointLight)>,
) {
    let Some(bench) = benches.first() else {
        return;
    };
    let built = bench.parts.iter().filter(|part| part.built);
    let scale: f32 = built.map(|part| part.light_scale).product();
    for (light, point) in &mut lights {
        let blend = smoothing_blend(light.follow_per_sec, time.delta_sec);
        point.intensity_lm = point.intensity_lm.lerp(light.intensity_lm * scale, blend);
    }
}

/// Looks at the chosen part from its own side, and keeps it off the middle so that the text has room.
pub(super) fn film_bench(
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    work: Res<BenchWork>,
    benches: Query<(EntityId, &Workbench)>,
    mut cameras: Query<(EntityId, &mut BenchCamera, &mut DepthOfField)>,
    mut places: Query<&mut Transform>,
) {
    let Some((bench, workbench)) = benches.first() else {
        return;
    };
    let Some((camera, film, focus)) = cameras.first_mut() else {
        return;
    };
    let Some(part) = workbench.parts.get(work.selected as usize) else {
        return;
    };
    let turn = Quat::from_axis_angle(Vec3::Y, Radians::from(part.yaw).0)
        * Quat::from_axis_angle(Vec3::X, Radians::from(part.pitch).0);
    let from_origin = Vec3::Y * part.height_m
        - turn * Vec3::X * (film.side_ratio * part.distance_m)
        - turn * Vec3::NEG_Z * part.distance_m;
    let Some(goal) = places
        .get(bench)
        .map(|place| place.position.translated(from_origin))
    else {
        return;
    };

    let blend = if film.placed && pages.shows(PAGE) {
        smoothing_blend(film.follow_per_sec, time.delta_sec)
    } else {
        1.0
    };
    if let Some(mut eye) = places.get_mut(camera) {
        eye.edit(|eye| {
            let way = goal.offset_from(eye.position).as_vec3();
            eye.position = eye.position.translated(way * blend);
            eye.rotation = eye.rotation.slerp(turn, blend);
        });
    }
    focus.focus_distance_m = focus.focus_distance_m.lerp(part.distance_m, blend);
    film.placed = true;
}

/// UI showcase: a part in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct BenchPartItem {
    pub name_key: String,
    pub cost: String,
    pub built: bool,
    pub for_sale: bool,
    pub current: bool,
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
        current: index == work.selected,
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
    types.component::<Workbench>();
    types.component::<BenchLight>();
    types.component::<BenchCamera>();
    types.resource::<BenchWork>();
    types.ui_actions::<WorkbenchAction>();
    types.view_model(view_workbench);
    types.view_model(view_bench_part);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_workbench)
        .after(turn_page);
    systems.add(SystemStage::Gameplay, light_bench);
    systems
        .add(SystemStage::Gameplay, film_bench)
        .after(step_camera_rigs)
        .after(update_scan);
}
