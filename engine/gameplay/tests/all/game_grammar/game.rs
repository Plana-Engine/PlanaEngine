//! What a game may import from `plana_world`, each name used the way games use it. These `use` lines are the only list:
//! `tests/repository` compares it with the samples. Games outside this repository are written with the same names, so
//! what stops this file from compiling stops them too, and how the world keeps its data behind them is free to change.
//!
//! The names are those of the samples, and `SrvMut`, `DebugDraw` and `LineStyle`, with which the guide that the engine
//! wrote into new games until January 2027 told them to draw their debug lines.

use plana_core::asset_path::{MeshPath, PrefabPath, SoundCuePath};
use plana_core::math::{Quat, Vec3, Vec4};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_world::components::{
    Camera, ChildOf, DepthOfField, DirectionalLight, Environment, Exposure, GlobalTransform,
    MaterialOverride, Mesh, ParticleBurstRequest, ParticleEffect, PointLight, Projection,
    SequencePlayRequest, SequencePlayer, SequencePlayerRuntime, SoundPlayRequest, Transform,
    Visibility, VisibilityMode,
};
use plana_world::debug_draw::{DebugDraw, LineStyle};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Messages, Res, ResMut, Sender, SrvMut, Taker};
use plana_world::world::{Commands, Entities, Message, Request, SharedBy};
use plana_world::{Component, Reflect, Resource, SystemParam, ViewModel};

pub const MOTH: &str = "game://prefabs/moth.prefab.json";

/// A lantern that burns down
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(PointLight))]
pub struct Lantern {
    #[field(default = 1.0, at_least = 0.0)]
    pub fuel_sec: f32,
    pub sound: Option<SoundCuePath>,
    #[field(transient, read_only)]
    pub lit: bool,
}

/// Who lights the lanterns
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Watchman {
    #[field(default = 2.0)]
    pub speed_mps: f32,
}

/// Comes to the light
#[derive(Clone, Debug, Reflect, Component)]
pub struct Moth {}

/// Added to a lantern that has no fuel left
#[derive(Clone, Debug, Reflect, Component)]
pub struct BurntOut {}

#[derive(Clone, Debug, Reflect)]
pub struct LightLanternRequest {
    pub lantern: EntityRef,
    pub watchman: EntityRef,
}
impl Request for LightLanternRequest {}

#[derive(Clone, Debug, Reflect)]
pub struct LanternLitMessage {
    #[field(replicated)]
    pub lantern: EntityRef,
    #[field(replicated)]
    pub watchman: EntityRef,
}
impl Message for LanternLitMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::OwnerOf(|lit| lit.watchman);
}

#[derive(Clone, Debug, Reflect)]
pub struct LanternBurntOutMessage {
    #[field(replicated)]
    pub lantern: EntityRef,
}
impl Message for LanternBurntOutMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::Host;
}

/// The count of the night
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Night {
    pub lit: u32,
    pub burnt_out: u32,
}

/// What a screen shows of the night
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct NightViewModel {
    pub burning: u32,
    pub lit: u32,
}

#[derive(SystemParam)]
pub struct LanternEffects<'w> {
    sounds: Sender<'w, SoundPlayRequest>,
    sparks: Sender<'w, ParticleBurstRequest>,
    cutscenes: Sender<'w, SequencePlayRequest>,
}

impl LanternEffects<'_> {
    fn play(&mut self, lantern: EntityRef, sound: Option<&SoundCuePath>) {
        if let Some(cue) = sound {
            self.sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(lantern),
                ..SoundPlayRequest::default()
            });
        }
        self.sparks.send(ParticleBurstRequest { effect: lantern });
        let cutscene = SequencePlayRequest::play_from_start(lantern);
        self.cutscenes.send(cutscene);
    }
}

fn walk(time: Res<FixedTime>, mut watchmen: Query<(&Watchman, &mut Transform)>) {
    for (watchman, mut transform) in &mut watchmen {
        let step = transform.forward() * watchman.speed_mps * time.delta_sec;
        transform.edit(|place| place.position = place.position.translated(step));
    }
}

fn light_lanterns(
    entities: &Entities,
    mut requests: Taker<LightLanternRequest>,
    mut lanterns: Query<&mut Lantern>,
    mut lit: MessageWriter<LanternLitMessage>,
    mut effects: LanternEffects,
) {
    for request in requests.take() {
        let lantern = entities.resolve(&request.lantern);
        let Some(lantern) = lantern.and_then(|entity| lanterns.get_mut(entity)) else {
            continue;
        };
        lantern.lit = true;
        effects.play(request.lantern, lantern.sound.as_ref());
        lit.write(LanternLitMessage {
            lantern: request.lantern,
            watchman: request.watchman,
        });
    }
}

fn burn_lanterns(
    entities: &Entities,
    time: Res<FixedTime>,
    mut lanterns: Query<(EntityId, &mut Lantern, &mut PointLight)>,
    mut burnt_out: MessageWriter<LanternBurntOutMessage>,
    commands: Commands<(BurntOut, ParticleEffect)>,
) {
    for (entity, lantern, light) in lanterns.iter_mut() {
        light.intensity_lm = if lantern.lit { 800.0 } else { 0.0 };
        if !lantern.lit {
            continue;
        }
        lantern.fuel_sec = (lantern.fuel_sec - time.delta_sec).max(0.0);
        if lantern.fuel_sec <= 0.0 {
            lantern.lit = false;
            commands.insert(entity, BurntOut::default());
            commands.remove::<ParticleEffect, _>(entity);
            burnt_out.write(LanternBurntOutMessage {
                lantern: entities.make_ref(entity),
            });
        }
    }
}

fn count_night(
    lit: Messages<LanternLitMessage>,
    burnt_out: Messages<LanternBurntOutMessage>,
    mut night: ResMut<Night>,
) {
    night.lit += lit.len() as u32;
    night.burnt_out += burnt_out.iter().count() as u32;
}

/// A moth comes to each lantern that is lit, and one sits on the watchman.
fn spawn_moths(
    entities: &Entities,
    lit: Messages<LanternLitMessage>,
    places: Query<&GlobalTransform, With<Lantern>>,
    commands: Commands,
) {
    let moth = PrefabPath::new(MOTH);
    for message in lit.iter() {
        let lantern = entities.resolve(&message.lantern);
        if let Some(place) = lantern.and_then(|lantern| places.get(lantern)) {
            let above = place.transform_point3(Vec3::Y);
            let options = SpawnOptions::at(above)
                .with_rotation(Quat::IDENTITY)
                .edit_root::<Mesh>(|mesh| {
                    mesh.mesh_asset_path = Some(MeshPath::new("game://meshes/moth.pmesh"));
                });
            commands.spawn_prefab(&moth, options);
        }
        commands.spawn_prefab(&moth, SpawnOptions::under(message.watchman));
    }
}

/// The moths leave when a lantern burns out.
fn chase_moths_away(
    burnt_out: Messages<LanternBurntOutMessage>,
    moths: Query<EntityId, With<Moth>>,
    commands: Commands,
) {
    if burnt_out.is_empty() {
        return;
    }
    for moth in &moths {
        commands.despawn(moth);
    }
}

fn dress_children(
    entities: &Entities,
    lanterns: Query<&Lantern>,
    mut glasses: Query<(&ChildOf, &mut MaterialOverride, &mut Visibility)>,
) {
    for (child_of, material, mut visibility) in glasses.iter_mut() {
        let lantern = child_of.parent.as_ref();
        let lantern = lantern.and_then(|parent| entities.resolve(parent));
        let Some(lantern) = lantern.and_then(|entity| lanterns.get(entity)) else {
            continue;
        };
        material.tint_color = Vec4::splat(if lantern.lit { 1.0 } else { 0.2 });
        let value = if lantern.fuel_sec > 0.0 {
            VisibilityMode::Inherited
        } else {
            VisibilityMode::Hidden
        };
        visibility.set(Visibility { value });
    }
}

fn darken_sky(mut suns: Query<(&mut DirectionalLight, Option<&mut Environment>)>) {
    if let Some((sun, sky)) = suns.first_mut() {
        sun.illuminance_lux = 0.2;
        if let Some(sky) = sky {
            sky.sky_luminance_nits = 0.01;
        }
    }
}

type Lenses<'a> = (
    &'a mut Camera,
    &'a mut Projection,
    &'a mut Exposure,
    &'a mut DepthOfField,
);

/// The cameras look at the lantern whose cutscene runs.
fn focus_cameras(
    entities: &Entities,
    cutscenes: Query<(EntityId, &SequencePlayer, &SequencePlayerRuntime)>,
    mut cameras: Query<Lenses<'static>>,
) {
    let running = cutscenes.iter().find(|(_, _, player)| player.is_running());
    let target = running.and_then(|(lantern, _, _)| entities.find_ref(lantern));
    for (camera, projection, exposure, lens) in cameras.iter_mut() {
        if lens.focus_target != target {
            camera.mark_cut();
        }
        lens.focus_target = target;
        projection.fov_y_deg.0 = if target.is_some() { 30.0 } else { 55.0 };
        exposure.ev100 = 2.0;
    }
}

fn draw_reach(mut lines: SrvMut<DebugDraw>, watchmen: Query<&GlobalTransform, With<Watchman>>) {
    for place in watchmen.iter() {
        let style = LineStyle::color(Vec4::splat(1.0));
        lines.wire_sphere(place.position, 1.5, style);
    }
}

fn night_view_model(night: Res<Night>, lanterns: Query<&Lantern>) -> NightViewModel {
    NightViewModel {
        burning: lanterns.iter().filter(|lantern| lantern.lit).count() as u32,
        lit: night.lit,
    }
}

pub struct LanternGame;

impl Game for LanternGame {
    fn name(&self) -> &'static str {
        "lanterns"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.component::<Lantern>();
        types.component::<Watchman>();
        types.component::<Moth>();
        types.component::<BurntOut>();
        types.request::<LightLanternRequest>();
        types.message::<LanternLitMessage>();
        types.message::<LanternBurntOutMessage>();
        types.resource::<Night>();
        types.view_model(night_view_model);
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::PrePhysics, walk);
        systems.add(SystemStage::PostPhysics, focus_cameras);
        systems.add(SystemStage::Gameplay, light_lanterns);
        systems
            .add(SystemStage::Gameplay, burn_lanterns)
            .after(light_lanterns);
        systems.add(SystemStage::Gameplay, count_night);
        systems.add(SystemStage::Gameplay, spawn_moths);
        systems.add(SystemStage::Gameplay, chase_moths_away);
        systems.add(SystemStage::Gameplay, dress_children);
        systems.add(SystemStage::Gameplay, darken_sky);
        systems.add(SystemStage::Gameplay, draw_reach);
    }
}
