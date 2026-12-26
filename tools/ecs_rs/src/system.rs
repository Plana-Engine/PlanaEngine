//! Systems: functions that run in a stage of each tick or frame, with the access that their parameters declare.

use crate::NamedEnum;
use crate::pool::{Component, Open};
use crate::reflect;
use crate::world::World;
use crate::world::params::SystemFn;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StageRules {
    /// Runs once per fixed tick; otherwise once per frame.
    pub on_fixed_tick: bool,
    /// The commands apply when it ends.
    pub changes_structure: bool,
}

/// An enum of stages, in the order they run.
pub trait Stage: reflect::NamedEnum + PartialOrd + std::fmt::Debug {
    fn rules(self) -> StageRules;
    fn all() -> impl Iterator<Item = Self> {
        Self::ALL.iter().map(|&(_, stage)| stage)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
pub enum SystemStage {
    /// Turn input, UI and cutscenes into what characters should do.
    Input,
    /// Move things physics must see this tick.
    PrePhysics,
    /// Transforms into physics, the step, and back.
    Physics,
    /// Correct what physics placed, before the camera and the game rules see it.
    PostPhysics,
    /// The camera, interaction, AI and the game rules.
    Gameplay,
    /// Poses, then the particles and sounds they place.
    Animation,
    StateTransition,
    /// Engine only, once per frame: what to draw between two ticks.
    FrameUpdate,
    /// Engine only: the data the renderer takes.
    Extract,
    /// No systems, only the time drawing takes.
    Render,
}

impl Stage for SystemStage {
    fn rules(self) -> StageRules {
        let simulates = self < Self::FrameUpdate;
        StageRules { on_fixed_tick: simulates, changes_structure: simulates }
    }
}

/// What a system reads and writes, by name.
#[derive(Clone, Debug, Default)]
pub struct Access {
    pub reads: Vec<&'static str>,
    pub writes: Vec<&'static str>,
    pub sends: Vec<&'static str>,
    pub takes: Vec<&'static str>,
    pub read_messages: Vec<&'static str>,
    pub written_messages: Vec<&'static str>,
    /// Named twice, once of them to write: two parameters cannot hold the same data then.
    pub(crate) clashes: Vec<&'static str>,
}

fn add(list: &mut Vec<&'static str>, name: &'static str) {
    if !list.contains(&name) {
        list.push(name);
    }
}

impl Access {
    pub fn read(&mut self, name: &'static str) {
        if self.writes.contains(&name) {
            add(&mut self.clashes, name);
        }
        add(&mut self.reads, name);
    }
    pub fn write(&mut self, name: &'static str) {
        if self.writes.contains(&name) || self.reads.contains(&name) {
            add(&mut self.clashes, name);
        }
        add(&mut self.writes, name);
    }
    pub fn read_message(&mut self, name: &'static str) {
        self.read(name);
        add(&mut self.read_messages, name);
    }
    pub fn write_message(&mut self, name: &'static str) {
        self.write(name);
        add(&mut self.written_messages, name);
    }
    fn use_queue(&mut self, name: &'static str) {
        if self.sends.contains(&name) || self.takes.contains(&name) {
            add(&mut self.clashes, name);
        }
    }
    pub fn send(&mut self, name: &'static str) {
        self.use_queue(name);
        add(&mut self.sends, name);
    }
    pub fn take(&mut self, name: &'static str) {
        self.use_queue(name);
        add(&mut self.takes, name);
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ScopeOrder {
    #[default]
    AfterOthers,
    BeforeOthers,
}

/// Only for a fixed-tick system: the systems of a per-frame stage run in every pause.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum WhilePaused {
    #[default]
    Stops,
    /// A menu or another paused game state.
    RunsInGamePause,
    /// Also a pause from the Editor or an agent, and a frame that shows edits without a tick.
    RunsInAnyPause,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum RunsOn {
    #[default]
    EveryMachine,
    /// Decides what happens to everyone, such as spawning a wave. The others see what it changed in replicated
    /// entities. A system that moves entities or draws them runs on every machine and leaves alone what another
    /// machine steers.
    HostOnly,
}

pub(crate) type Run = Box<dyn Fn(&mut World)>;

/// Within its stage a system runs after the systems that write what it reads. `after` and `before` order what the
/// access cannot: both write the same data, each reads what the other writes, or the value of the last tick is wanted.
pub struct System<S = SystemStage> {
    pub name: String,
    pub stage: S,
    pub after: Vec<String>,
    pub before: Vec<String>,
    pub access: Access,
    /// It writes only entities with one of these components.
    pub writes_only_with: Vec<&'static str>,
    pub scope_order: ScopeOrder,
    /// Systems with different cases of one switch never run in the same tick, so they need no order between them.
    pub only_in: Option<(String, String)>,
    pub in_pause: WhilePaused,
    pub runs_on: RunsOn,
    pub(crate) run: Run,
}

impl<S: Stage> System<S> {
    pub fn new<Params>(name: impl Into<String>, stage: S, run: impl SystemFn<Open, Params>) -> Self {
        Self::declared_by(name, stage, run)
    }

    /// For a system that writes engine state of the module that holds the key.
    pub fn with_key<K, Params>(
        name: impl Into<String>,
        stage: S,
        _key: &K,
        run: impl SystemFn<K, Params>,
    ) -> Self {
        Self::declared_by(name, stage, run)
    }

    fn declared_by<K, Params, F: SystemFn<K, Params>>(name: impl Into<String>, stage: S, run: F) -> Self {
        let mut access = Access::default();
        F::declare(&mut access);
        // What a system writes it also reads, and one name is enough.
        access.reads.retain(|name| !access.writes.contains(name));
        Self { access, ..Self::exclusive(name, stage, move |world| run.run(world)) }
    }

    /// Gets the whole world and declares nothing, so it takes no part in the order by access.
    pub fn exclusive(name: impl Into<String>, stage: S, run: impl Fn(&mut World) + 'static) -> Self {
        Self {
            name: name.into(),
            stage,
            after: Vec::new(),
            before: Vec::new(),
            access: Access::default(),
            writes_only_with: Vec::new(),
            scope_order: ScopeOrder::default(),
            only_in: None,
            in_pause: WhilePaused::default(),
            runs_on: RunsOn::default(),
            run: Box::new(run),
        }
    }

    #[must_use]
    pub fn after(mut self, name: impl Into<String>) -> Self {
        self.after.push(name.into());
        self
    }
    #[must_use]
    pub fn before(mut self, name: impl Into<String>) -> Self {
        self.before.push(name.into());
        self
    }
    /// It writes only entities that have a `T`: the camera rig moves cameras, nothing else. A system that writes the
    /// same data and names no `T` means other entities, so it needs no `after` or `before`.
    #[must_use]
    pub fn writes_only_with<T: Component>(mut self, order: ScopeOrder) -> Self {
        self.writes_only_with.push(T::NAME);
        self.scope_order = order;
        self
    }
    #[must_use]
    pub fn only_in(mut self, switch: impl Into<String>, case: impl Into<String>) -> Self {
        self.only_in = Some((switch.into(), case.into()));
        self
    }
    #[must_use]
    pub fn in_pause(mut self, in_pause: WhilePaused) -> Self {
        self.in_pause = in_pause;
        self
    }
    #[must_use]
    pub fn on_host_only(mut self) -> Self {
        self.runs_on = RunsOn::HostOnly;
        self
    }
}
