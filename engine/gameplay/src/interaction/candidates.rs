//! What each interactor could use now.

use std::cmp::Ordering;

use plana_core::math::{DVec3, Quat, Vec3, WorldPosition};
use plana_core::uuid::Uuid;
use plana_physics::components::SensorRuntime;
use plana_physics::queries::{PhysicsQueryFilter, ProbeShape, ShapeSweep};
use plana_world::SystemParam;
use plana_world::components::{Camera, ChildOf, GameplayKey, GlobalTransform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::MAX_PARENT_DEPTH;
use plana_world::world::params::{Res, Steering};
use plana_world::world_systems::ActiveCamera;

use super::target::{Actor, Target, Targets};
use super::{InteractionAvailability, InteractionProbeMode, Interactor, InteractorRuntime};
use crate::camera_rig::{CameraRig, FirstPersonCamera, FixedAngleCamera, ThirdPersonCamera};
use crate::player::Players;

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

fn find_target_in_front(
    targets: &Targets,
    actor: &Actor,
    start: WorldPosition,
    direction: Vec3,
    length_m: f64,
) -> Option<EntityId> {
    let hit = targets.physics.sweep_closest(&ShapeSweep {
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
    })?;
    let target = targets.find_enabled(hit.entity)?;
    let is_in_reach = hit.contact_point.distance_to(actor.place.position) <= target.reach_m(actor);
    (is_in_reach && !target.settings.actions.is_empty()).then_some(hit.entity)
}

struct ProximityScore {
    has_available_action: bool,
    /// Of the actions that are shown; `None` when there are none.
    best_priority: Option<i32>,
    closeness: f32,
    uuid: Option<Uuid>,
}

impl ProximityScore {
    fn is_better_than(&self, other: &Self) -> bool {
        const TIE_TOLERANCE: f32 = 1.0e-5;
        let rank = |score: &Self| {
            (
                score.best_priority.is_some(),
                score.has_available_action,
                score.best_priority,
            )
        };
        match rank(self).cmp(&rank(other)) {
            Ordering::Equal if (self.closeness - other.closeness).abs() > TIE_TOLERANCE => {
                self.closeness > other.closeness
            }
            Ordering::Equal => self.uuid < other.uuid,
            order => order == Ordering::Greater,
        }
    }
}

/// 1 for a target straight ahead, -1 for one behind, seen from above.
fn horizontal_alignment(aim: Vec3, to_target: DVec3) -> f32 {
    const SHORTEST: f64 = 1.0e-5;
    let aim = DVec3::new(f64::from(aim.x), 0.0, f64::from(aim.z));
    let to_target = DVec3::new(to_target.x, 0.0, to_target.z);
    if aim.length() <= SHORTEST || to_target.length() <= SHORTEST {
        return 1.0;
    }
    aim.normalize().dot(to_target.normalize()) as f32
}

/// `None` when the target is out of reach or every action it offers needs a line of sight that is blocked.
fn score_target(
    entities: &Entities,
    actor: &Actor,
    aim: Vec3,
    target: &Target,
) -> Option<ProximityScore> {
    const ALIGNMENT_WEIGHT: f32 = 0.5;
    let reach_m = target.reach_m(actor);
    let distance_m = target.distance_m(actor);
    if reach_m <= 0.0 || distance_m > reach_m {
        return None;
    }
    let actions = &target.settings.actions;
    let sees_target =
        actions.iter().any(|action| action.requires_line_of_sight) && target.is_seen_by(actor);
    let reached = || {
        actions
            .iter()
            .filter(|action| sees_target || !action.requires_line_of_sight)
    };
    reached().next()?;
    let to_target = target.center().offset_from(actor.place.position);
    Some(ProximityScore {
        has_available_action: reached()
            .any(|action| action.availability == InteractionAvailability::Available),
        best_priority: reached()
            .filter(|action| action.availability != InteractionAvailability::Hidden)
            .map(|action| action.priority)
            .max(),
        closeness: 1.0 - (distance_m / reach_m) as f32
            + ALIGNMENT_WEIGHT * horizontal_alignment(aim, to_target),
        uuid: entities.uuid(target.entity),
    })
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Finder<'w> {
    entities: &'w Entities,
    targets: Targets<'w>,
    views: Views<'w>,
    sensors: Query<'w, &'static SensorRuntime>,
}

impl Finder<'_> {
    /// What the sensor of the interactor holds, or everything when it has none.
    fn list_nearby(&self, actor: &Actor) -> Vec<EntityId> {
        let named = &actor.settings.proximity_sensor;
        let sensor = if named.is_set() {
            self.entities.resolve(named)
        } else {
            Some(actor.entity)
        };
        let sensor = sensor.and_then(|sensor| self.sensors.get(sensor));
        let mut nearby: Vec<_> = match sensor {
            Some(sensor) => (sensor.inside.iter())
                .filter_map(|inside| self.entities.resolve(inside))
                .collect(),
            None if named.is_set() => Vec::new(),
            None => (self.targets.interactables.iter())
                .map(|(entity, _)| entity)
                .collect(),
        };
        nearby.retain(|&entity| entity != actor.entity);
        nearby
    }

    fn find_nearby(
        &self,
        actor: &Actor,
        aim: Vec3,
        previous: Option<EntityId>,
    ) -> Option<EntityId> {
        let mut best = None::<(EntityId, ProximityScore)>;
        for entity in self.list_nearby(actor) {
            let target = self.targets.find_enabled(entity);
            let score = target.and_then(|target| score_target(self.entities, actor, aim, &target));
            let Some(mut score) = score else {
                continue;
            };
            if previous == Some(entity) {
                score.closeness += actor.settings.focus_stickiness_weight;
            }
            if (best.as_ref()).is_none_or(|(_, best)| score.is_better_than(best)) {
                best = Some((entity, score));
            }
        }
        best.map(|(entity, _)| entity)
    }

    fn find_candidate(&self, actor: &Actor, previous: Option<EntityId>) -> Option<EntityId> {
        let forward = actor.place.forward();
        let reach_m = f64::from(actor.settings.reach_m);
        match actor.settings.probe_mode {
            InteractionProbeMode::Manual => None,
            InteractionProbeMode::Proximity => self.find_nearby(actor, forward, previous),
            InteractionProbeMode::BodyForward => {
                let start = actor.place.transform_point3(actor.settings.probe_offset_m);
                find_target_in_front(&self.targets, actor, start, forward, reach_m)
            }
            mode @ (InteractionProbeMode::Camera | InteractionProbeMode::CameraOrProximity) => {
                let camera = self.views.camera_of(actor.entity);
                let looked_at = camera.and_then(|camera| {
                    let start = camera.position;
                    let length_m = start.distance_to(actor.place.position) + reach_m;
                    find_target_in_front(&self.targets, actor, start, camera.forward(), length_m)
                });
                if looked_at.is_some() || mode == InteractionProbeMode::Camera {
                    return looked_at;
                }
                let aim = camera.map_or(forward, GlobalTransform::forward);
                self.find_nearby(actor, aim, previous)
            }
        }
    }
}

pub(super) fn find_interaction_candidates(
    finder: Finder,
    steering: Steering,
    mut interactors: Query<(
        EntityId,
        &Interactor,
        &mut InteractorRuntime,
        &GlobalTransform,
    )>,
) {
    for (entity, settings, focus, place) in &mut interactors {
        if steering.is_elsewhere(entity) {
            continue;
        }
        if focus.in_progress {
            focus.candidate = focus.focused;
            continue;
        }
        let actor = Actor {
            entity,
            settings,
            place,
        };
        let previous = finder.entities.resolve(&focus.focused);
        focus.candidate = finder
            .find_candidate(&actor, previous)
            .map_or_else(EntityRef::default, |target| {
                finder.entities.make_ref(target)
            });
    }
}
