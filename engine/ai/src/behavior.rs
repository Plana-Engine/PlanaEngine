//! Behaviors: states of an NPC and what moves it from one to the next. What it does in a state is up to the game.

use std::rc::Rc;

use crate::navigation::components::{NavigationAgentRuntime, NavigationAgentStatus};
use log::warn;
use plana_core::asset_path::BehaviorPath;
use plana_core::files::Files;
use plana_core::json_library::JsonLibrary;
use plana_core::string_id::StringId;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, SrvMut, Steering, Taker};
use plana_world::world::{Entities, Request, Service};
use plana_world::{Component, Reflect};

use crate::AiKey;
use crate::perception::PerceptionRuntime;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum BehaviorCondition {
    SeesTarget,
    NotSeenFor { after_sec: f32 },
    HearsNoise,
    Arrived,
    Unreachable,
    TimeInState { after_sec: f32 },
    Event(StringId),
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BehaviorTransition {
    pub from: StringId,
    pub to: StringId,
    pub when: BehaviorCondition,
}

/// A `.behavior.json` file. Of the transitions that hold, the first is taken.
#[derive(Clone, Debug, PartialEq)]
pub struct BehaviorDescription {
    pub initial_state: StringId,
    pub transitions: Vec<BehaviorTransition>,
}

impl BehaviorDescription {
    fn has_state(&self, state: StringId) -> bool {
        let named = |transition: &BehaviorTransition| [transition.from, transition.to];
        state == self.initial_state
            || self
                .transitions
                .iter()
                .flat_map(named)
                .any(|named| named == state)
    }
}

/// The behavior files that were read.
pub struct BehaviorService {
    pub behaviors: JsonLibrary<BehaviorDescription>,
    files: Rc<dyn Files>,
}

impl BehaviorService {
    pub fn new(files: Rc<dyn Files>) -> Self {
        Self {
            behaviors: JsonLibrary::default(),
            files,
        }
    }
}

impl Service for BehaviorService {
    const SERVICE_NAME: &'static str = "BehaviorService";
    type Key = AiKey;
}

/// An NPC's controller: the entity it steers now (like Player.controlled); it keeps the decisions, the controlled entity
/// its senses and legs.
#[derive(Clone, Debug, Reflect, Component)]
pub struct AiController {
    /// Uuid of the entity this controller steers now; unset = none
    pub controlled: Option<EntityRef>,
}

/// Moves the AI controller through the states of a behavior file, on what its controlled entity perceives
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(AiController))]
pub struct Behavior {
    /// The .behavior.json file
    pub behavior: Option<BehaviorPath>,
}

/// The entity's behavior state (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AiKey, runtime_of = Behavior)]
pub struct BehaviorRuntime {
    pub state: Option<StringId>,
    pub state_sec: f32,
    pub since_seen_sec: f32,
}

/// An event for an entity's behavior
#[derive(Clone, Debug, Reflect)]
pub struct BehaviorEventRequest {
    /// Uuid of the AI controller
    pub agent: EntityRef,
    /// The event's name
    pub event: StringId,
}
impl Request for BehaviorEventRequest {}

/// What a transition can ask about this tick.
struct Situation<'a> {
    perception: Option<&'a PerceptionRuntime>,
    walk: Option<&'a NavigationAgentRuntime>,
    events: Vec<StringId>,
    delta_sec: f32,
}

impl Situation<'_> {
    fn sees_target(&self) -> bool {
        self.perception
            .is_some_and(|perception| perception.seen.is_some())
    }
    fn hears_noise(&self) -> bool {
        self.perception
            .is_some_and(|perception| perception.heard_level_fraction > 0.0)
    }
    fn walk_is(&self, status: NavigationAgentStatus) -> bool {
        self.walk.is_some_and(|walk| walk.status == status)
    }
    /// Rounded to the nearest tick.
    fn has_lasted(&self, elapsed_sec: f32, after_sec: f32) -> bool {
        elapsed_sec >= after_sec - 0.5 * self.delta_sec
    }

    fn fulfills(&self, condition: BehaviorCondition, behavior: &BehaviorRuntime) -> bool {
        match condition {
            BehaviorCondition::SeesTarget => self.sees_target(),
            BehaviorCondition::NotSeenFor { after_sec } => {
                behavior.since_seen_sec > 0.0 && self.has_lasted(behavior.since_seen_sec, after_sec)
            }
            BehaviorCondition::HearsNoise => self.hears_noise(),
            BehaviorCondition::Arrived => self.walk_is(NavigationAgentStatus::Arrived),
            BehaviorCondition::Unreachable => self.walk_is(NavigationAgentStatus::Unreachable),
            BehaviorCondition::TimeInState { after_sec } => {
                self.has_lasted(behavior.state_sec, after_sec)
            }
            BehaviorCondition::Event(event) => self.events.contains(&event),
        }
    }
}

pub(crate) fn run_behaviors(
    entities: &Entities,
    steering: Steering,
    time: Res<FixedTime>,
    mut service: SrvMut<BehaviorService>,
    mut requests: Taker<BehaviorEventRequest>,
    perceptions: Query<&PerceptionRuntime>,
    walks: Query<&NavigationAgentRuntime>,
    mut agents: Query<(EntityId, &AiController, &Behavior, &mut BehaviorRuntime)>,
) {
    let mut events = Vec::new();
    for BehaviorEventRequest { agent, event } in requests.take() {
        match entities
            .resolve(&agent)
            .filter(|&agent| agents.contains(agent))
        {
            Some(agent) => events.push((agent, event)),
            None => warn!(
                "BehaviorEventRequest dropped: entity {} has no Behavior",
                agent.id
            ),
        }
    }
    let BehaviorService { behaviors, files } = &mut *service;
    for (entity, controller, settings, behavior) in &mut agents {
        // Asked for without a path too, as the library then warns.
        let path = settings.behavior.as_deref().unwrap_or_default();
        let Some(machine) = behaviors.get_or_load(path, &**files) else {
            continue;
        };
        let body = entities.resolve(&controller.controlled);
        if steering.is_elsewhere(entity) || body.is_some_and(|body| steering.is_elsewhere(body)) {
            continue;
        }
        let own_events = events.iter().filter(|(agent, _)| *agent == entity);
        let situation = Situation {
            perception: body.and_then(|body| perceptions.get(body)),
            walk: body.and_then(|body| walks.get(body)),
            events: own_events.map(|(_, event)| *event).collect(),
            delta_sec: time.delta_sec,
        };
        if let Some(gone) = behavior.state.filter(|&state| !machine.has_state(state)) {
            warn!(
                "Behavior of entity {}: it was in the state '{gone}', which '{path}' does not have (any more); it starts again in '{}'",
                entities.make_ref(entity).id,
                machine.initial_state
            );
            *behavior = BehaviorRuntime::default();
        }
        if behavior.state.is_some() {
            behavior.state_sec += time.delta_sec;
        } else {
            behavior.state_sec = 0.0;
        }
        let state = *behavior.state.get_or_insert(machine.initial_state);
        if situation.sees_target() {
            behavior.since_seen_sec = 0.0;
        } else {
            behavior.since_seen_sec += time.delta_sec;
        }
        let taken = machine.transitions.iter().find(|transition| {
            transition.from == state && situation.fulfills(transition.when, behavior)
        });
        if let Some(transition) = taken {
            behavior.state = Some(transition.to);
            behavior.state_sec = 0.0;
        }
    }
}
