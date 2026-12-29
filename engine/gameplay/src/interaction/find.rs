//! Lists what each interactor could do now, before the rules of the game narrow it.

use std::cmp::Reverse;

use log::warn;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_physics::components::SensorRuntime;
use plana_physics::queries::{PhysicsQueryFilter, ProbeShape, ShapeSweep};
use plana_world::SystemParam;
use plana_world::components::{Camera, ChildOf, GameplayKey, GlobalTransform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::MAX_PARENT_DEPTH;
use plana_world::world::params::{Received, Res, ResMut, Steering, Taker};
use plana_world::world_systems::ActiveCamera;

use super::offers::{Asked, Ended, Judged, Pair, TickOffers};
use super::target::{Actor, Target, Targets};
use super::{
    IN_USE_REASON, InteractRequest, InteractableRuntime, InteractionAskMessage,
    InteractionAvailability, InteractionCanceledMessage, InteractionMessage, InteractionOptionItem,
    InteractionProbeMode, Interactor, InteractorRuntime,
};
use crate::camera_rig::{CameraRig, FirstPersonCamera, FixedAngleCamera, ThirdPersonCamera};
use crate::player::Players;
use crate::player_character_input::ListenedInputs;

/// From the other machines.
#[derive(SystemParam)]
pub(super) struct ReceivedNews<'w> {
    asks: Received<'w, InteractionAskMessage>,
    completed: Received<'w, InteractionMessage>,
    canceled: Received<'w, InteractionCanceledMessage>,
}

#[derive(SystemParam)]
struct Views<'w> {
    entities: &'w Entities,
    active: Res<'w, ActiveCamera>,
    players: Players<'w>,
    cameras: Query<'w, (EntityId, &'static Camera, &'static GlobalTransform)>,
    first_person: Query<'w, &'static FirstPersonCamera>,
    third_person: Query<'w, &'static ThirdPersonCamera>,
    fixed_angle: Query<'w, &'static FixedAngleCamera>,
    parents: Query<'w, &'static ChildOf>,
}

impl Views<'_> {
    fn followed_by(&self, camera: EntityId) -> Option<EntityId> {
        let first_person = self.first_person.get(camera);
        let third_person = self.third_person.get(camera);
        let fixed_angle = self.fixed_angle.get(camera);
        first_person
            .and_then(|rig| rig.followed(&self.players))
            .or_else(|| third_person?.followed(&self.players))
            .or_else(|| fixed_angle?.followed(&self.players))
    }

    fn is_attached_to(&self, entity: EntityId, ancestor: EntityId) -> bool {
        let parent_of = |&entity: &EntityId| {
            let child_of = self.parents.get(entity)?;
            self.entities.resolve(&child_of.parent)
        };
        std::iter::successors(Some(entity), parent_of)
            .skip(1)
            .zip(0..MAX_PARENT_DEPTH)
            .any(|(parent, _)| parent == ancestor)
    }

    /// The camera an interactor looks through: one whose rig follows it, else one attached under it, else the active
    /// camera unless that follows somebody else.
    fn camera_of(&self, interactor: EntityId) -> Option<&GlobalTransform> {
        let shown = || {
            self.cameras
                .iter()
                .filter(|(_, camera, _)| camera.is_active)
        };
        // The active camera before others, then the one with the lowest id.
        let best = |belongs: &dyn Fn(EntityId) -> bool| {
            shown()
                .filter(|&(entity, ..)| belongs(entity))
                .min_by_key(|&(entity, ..)| {
                    (
                        self.active.entity != Some(entity),
                        self.entities.uuid(entity),
                    )
                })
        };
        best(&|camera| self.followed_by(camera) == Some(interactor))
            .or_else(|| best(&|camera| self.is_attached_to(camera, interactor)))
            .or_else(|| {
                best(&|camera| {
                    self.active.entity == Some(camera) && self.followed_by(camera).is_none()
                })
            })
            .map(|(_, _, place)| place)
    }
}

/// How near a target is and whether anything stands between, for one interactor.
fn closeness_of(actor: &Actor, aim: Vec3, target: &Target) -> f32 {
    const ALIGNMENT_WEIGHT: f32 = 0.5;
    let distance_m = target.distance_m(actor);
    let reach_m = target.reach_m(actor);
    1.0 - (distance_m / reach_m) as f32
        + ALIGNMENT_WEIGHT * horizontal_alignment(aim, target.direction_from(actor))
}

/// 1 for a target straight ahead, -1 for one behind, seen from above.
fn horizontal_alignment(aim: Vec3, to_target: Vec3) -> f32 {
    const SHORTEST: f32 = 1.0e-5;
    let aim = Vec3::new(aim.x, 0.0, aim.z);
    let to_target = Vec3::new(to_target.x, 0.0, to_target.z);
    if aim.length() <= SHORTEST || to_target.length() <= SHORTEST {
        return 1.0;
    }
    aim.normalize().dot(to_target.normalize())
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Finder<'w> {
    entities: &'w Entities,
    targets: Targets<'w>,
    views: Views<'w>,
    sensors: Query<'w, &'static SensorRuntime>,
    runtimes: Query<'w, &'static InteractableRuntime>,
    listened: Res<'w, ListenedInputs>,
}

/// Whether the actions that need a line of sight are listed without one. What the camera looks at is listed: the player
/// sees it.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Unseen {
    Listed,
    LeftOut,
}

impl Finder<'_> {
    /// What the sphere hits first and what hangs under that, such as the seats of a car, which have no collider.
    fn find_in_front(
        &self,
        actor: &Actor,
        start: WorldPosition,
        direction: Vec3,
        length_m: f64,
    ) -> Vec<Pair> {
        let hit = self.targets.physics.sweep_closest(&ShapeSweep {
            shape: ProbeShape::Sphere {
                radius_m: actor.settings.probe_radius_m,
            },
            rotation: Quat::default(),
            start,
            end: start + direction.as_dvec3() * length_m,
            filter: PhysicsQueryFilter {
                ignore: &[actor.entity],
                ..PhysicsQueryFilter::default()
            },
        });
        let Some(hit) = hit else {
            return Vec::new();
        };
        let pair_up = |entity: EntityId| {
            let target = self.targets.find_enabled(entity)?;
            let distance_m = if entity == hit.entity {
                actor.distance_to(hit.contact_point)
            } else {
                target.distance_m(actor)
            };
            let closeness = -target.center().distance_to(hit.contact_point) as f32;
            (distance_m <= target.reach_m(actor))
                .then(|| self.pair_up(actor, &target, Some(closeness), Unseen::Listed))
        };
        self.targets
            .interactables
            .iter()
            .filter(|&(entity, _)| self.targets.is_part_of(entity, hit.entity))
            .filter_map(|(entity, _)| pair_up(entity))
            .collect()
    }

    /// What the sensor of the interactor holds, or everything when it has none.
    fn list_nearby(&self, actor: &Actor) -> Vec<EntityId> {
        let named = &actor.settings.proximity_sensor;
        let sensor = match named {
            Some(named) => self.entities.resolve(named),
            None => Some(actor.entity),
        };
        let sensor = sensor.and_then(|sensor| self.sensors.get(sensor));
        let mut nearby: Vec<_> = match sensor {
            Some(sensor) => (sensor.inside.iter())
                .filter_map(|inside| self.entities.resolve(inside))
                .collect(),
            None if named.is_some() => Vec::new(),
            None => (self.targets.interactables.iter())
                .map(|(entity, _)| entity)
                .collect(),
        };
        nearby.sort();
        nearby.dedup();
        nearby.retain(|&entity| entity != actor.entity);
        nearby
    }

    fn find_nearby(&self, actor: &Actor, aim: Vec3, previous: Option<EntityId>) -> Vec<Pair> {
        let pair_up = |entity| {
            let target = self.targets.find_enabled(entity)?;
            let reach_m = target.reach_m(actor);
            if reach_m <= 0.0 || target.distance_m(actor) > reach_m {
                return None;
            }
            let mut closeness = closeness_of(actor, aim, &target);
            if previous == Some(entity) {
                closeness += actor.settings.focus_stickiness_weight;
            }
            Some(self.pair_up(actor, &target, Some(closeness), Unseen::LeftOut))
        };
        self.list_nearby(actor)
            .into_iter()
            .filter_map(pair_up)
            .collect()
    }

    /// What the player of the interactor could mean.
    fn find_candidates(&self, actor: &Actor, previous: Option<EntityId>) -> Vec<Pair> {
        let forward = actor.place.forward();
        let reach_m = f64::from(actor.settings.reach_m);
        match actor.settings.probe_mode {
            InteractionProbeMode::Manual => Vec::new(),
            InteractionProbeMode::Proximity => self.find_nearby(actor, forward, previous),
            InteractionProbeMode::BodyForward => {
                let start = actor.place.transform_point3(actor.settings.probe_offset_m);
                self.find_in_front(actor, start, forward, reach_m)
            }
            mode @ (InteractionProbeMode::Camera | InteractionProbeMode::CameraOrProximity) => {
                let camera = self.views.camera_of(actor.entity);
                let looked_at = camera.map_or_else(Vec::new, |camera| {
                    let start = camera.position;
                    let length_m = start.distance_to(actor.place.position) + reach_m;
                    self.find_in_front(actor, start, camera.forward(), length_m)
                });
                if !looked_at.is_empty() || mode == InteractionProbeMode::Camera {
                    return looked_at;
                }
                let aim = camera.map_or(forward, GlobalTransform::forward);
                self.find_nearby(actor, aim, previous)
            }
        }
    }

    /// What the target offers the actor before the rules of the game. While another uses it, that is shown.
    fn pair_up(
        &self,
        actor: &Actor,
        target: &Target,
        closeness: Option<f32>,
        unseen: Unseen,
    ) -> Pair {
        let player = self.views.players.controlling(actor.entity);
        let interact = player.and_then(|(_, player)| self.listened.for_player(player).interact);
        let actions = &target.settings.actions;
        let is_seen = unseen == Unseen::Listed
            || (actions.iter().any(|action| action.requires_line_of_sight)
                && target.is_seen_by(actor));
        let runtime = self.runtimes.get(target.entity);
        let user = self.entities.make_ref(actor.entity);
        let is_in_use = !target.settings.shared
            && runtime.is_some_and(|runtime| runtime.is_used_by_others_than(user));
        let is_occupied_by_user = runtime.is_some_and(|runtime| runtime.is_occupied_by(user));
        let mut offers: Vec<_> = actions
            .iter()
            .filter(|action| !action.action.is_empty())
            .filter(|action| is_seen || !action.requires_line_of_sight)
            .filter(|action| !(is_occupied_by_user && action.stays_occupied))
            .map(|action| Judged {
                option: InteractionOptionItem {
                    action: action.action,
                    input_action: action.input_action.or(interact),
                    prompt: action.prompt.clone(),
                    disabled_reason: if is_in_use { IN_USE_REASON } else { "" }.to_owned(),
                    availability: if is_in_use {
                        InteractionAvailability::Disabled
                    } else {
                        InteractionAvailability::Available
                    },
                    priority: action.priority,
                    duration_sec: action.duration_sec,
                },
                requires_line_of_sight: action.requires_line_of_sight,
                refused_at: None,
            })
            .collect();
        offers.sort_by_key(|offer| Reverse(offer.option.priority));
        Pair {
            user: actor.entity,
            target: target.entity,
            closeness,
            offers,
        }
    }
}

pub(super) fn find_interaction_offers(
    finder: Finder,
    steering: Steering,
    time: Res<FixedTime>,
    interactors: Query<(EntityId, &Interactor, &InteractorRuntime, &GlobalTransform)>,
    received: ReceivedNews,
    mut requests: Taker<InteractRequest>,
    mut tick: ResMut<TickOffers>,
) {
    let entities = finder.entities;
    let mut pairs = Vec::new();
    for (entity, settings, focus, place) in &interactors {
        let actor = Actor {
            entity,
            settings,
            place,
        };
        if !steering.is_elsewhere(entity) && focus.in_progress().is_none() {
            let previous = entities.resolve(&focus.focused);
            pairs.append(&mut finder.find_candidates(&actor, previous));
        }
        let me = entities.make_ref(entity);
        let new = received.asks.iter().filter(|ask| ask.interactor == me);
        let open = focus.asks.iter().map(|ask| ask.target);
        for target in open.chain(new.filter_map(|ask| ask.target)) {
            let Some(target) = entities.resolve(&target) else {
                continue;
            };
            add_pair(&mut pairs, &finder, &actor, target);
        }
    }

    // Requests wait for the end of a pause.
    let taken = if time.is_paused() {
        Vec::new()
    } else {
        requests.take()
    };
    let mut asked = Vec::new();
    for request in taken {
        let user = entities.resolve(&request.interactor);
        let Some((user, settings, _, place)) = user.and_then(|user| interactors.get(user)) else {
            warn!(
                "InteractRequest dropped: entity {} has no Interactor",
                request.interactor.id
            );
            continue;
        };
        // The same request is made where the character is steered.
        if steering.is_elsewhere(user) {
            continue;
        }
        let Some(target) = entities
            .resolve(&request.target)
            .filter(|&target| finder.targets.interactables.contains(target))
        else {
            warn!(
                "InteractRequest dropped: entity {} is not an Interactable",
                request.target.id
            );
            continue;
        };
        let actor = Actor {
            entity: user,
            settings,
            place,
        };
        add_pair(&mut pairs, &finder, &actor, target);
        asked.push(Asked {
            user,
            target,
            action: request.action,
        });
    }
    let completed = received.completed.iter().map(|end| Ended {
        interactor: end.interactor,
        target: end.target,
        action: end.action,
    });
    let canceled = received.canceled.iter().map(|end| Ended {
        interactor: end.interactor,
        target: end.target,
        action: end.action,
    });
    *tick = TickOffers {
        pairs,
        requests: asked,
        asks: received.asks.to_vec(),
        ends: completed.chain(canceled).collect(),
    };
}

fn add_pair(pairs: &mut Vec<Pair>, finder: &Finder, actor: &Actor, target: EntityId) {
    let is_known = |pair: &Pair| pair.user == actor.entity && pair.target == target;
    if !pairs.iter().any(is_known)
        && let Some(target) = finder.targets.find_enabled(target)
    {
        pairs.push(finder.pair_up(actor, &target, None, Unseen::Listed));
    }
}
