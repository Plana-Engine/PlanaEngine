//! Systems: functions that run in a stage of each tick or frame, with the access that their parameters declare.

use std::any::type_name;
use std::fmt;
use std::sync::Arc;

use crate::NamedEnum;
use crate::pool::Component;
use crate::world::World;
use crate::world::params::SystemFn;
use plana_core::error::Result;
use plana_core::{bail, reflect};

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
        StageRules {
            on_fixed_tick: simulates,
            changes_structure: simulates,
        }
    }
}

/// A component and a resource may have the same name: a screen shows what the component `Bag` holds by the resource
/// `Bag`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Accessed {
    Component(&'static str),
    Message(&'static str),
    /// Also a `Service`.
    Resource(&'static str),
}

impl Accessed {
    pub fn name(self) -> &'static str {
        match self {
            Self::Component(name) | Self::Message(name) | Self::Resource(name) => name,
        }
    }
}

/// What a system reads and writes.
#[derive(Clone, Debug, Default)]
pub struct Access {
    pub reads: Vec<Accessed>,
    pub writes: Vec<Accessed>,
    pub sends: Vec<&'static str>,
    pub takes: Vec<&'static str>,
    pub read_messages: Vec<&'static str>,
    pub written_messages: Vec<&'static str>,
    /// Named twice, once of them to write: two parameters cannot hold the same data then.
    pub(crate) clashes: Vec<&'static str>,
}

fn add<T: PartialEq>(list: &mut Vec<T>, entry: T) {
    if !list.contains(&entry) {
        list.push(entry);
    }
}

impl Access {
    pub fn read(&mut self, data: Accessed) {
        if self.writes.contains(&data) {
            add(&mut self.clashes, data.name());
        }
        add(&mut self.reads, data);
    }
    pub fn write(&mut self, data: Accessed) {
        if self.writes.contains(&data) || self.reads.contains(&data) {
            add(&mut self.clashes, data.name());
        }
        add(&mut self.writes, data);
    }
    pub fn read_message(&mut self, name: &'static str) {
        self.read(Accessed::Message(name));
        add(&mut self.read_messages, name);
    }
    pub fn write_message(&mut self, name: &'static str) {
        self.write(Accessed::Message(name));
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

pub(crate) type Run = Box<dyn Fn(&mut World)>;

/// What `Scheduler::add` gives, to say more about the system it added.
///
/// Within its stage a system runs after the systems that write what it reads. `after` and `before` order what the
/// access cannot: both write the same data, each reads what the other writes, or the value of the last tick is wanted.
pub struct System<S = SystemStage> {
    pub(crate) name: Arc<str>,
    /// By which `after` and `before` know a function.
    pub(crate) function: &'static str,
    pub(crate) stage: S,
    pub(crate) after: Vec<SystemName>,
    pub(crate) before: Vec<SystemName>,
    pub access: Access,
    pub(crate) writes_only_with: Vec<&'static str>,
    pub(crate) scope_order: ScopeOrder,
    pub(crate) before_writers_of: Option<Accessed>,
    pub(crate) only_in: Option<(&'static str, Vec<&'static str>)>,
    fault: Option<String>,
    pub(crate) in_pause: WhilePaused,
    pub(crate) run: Run,
}

/// "showcase.use_doors" for `showcase::interaction_showcase::doors::use_doors`, the name of a system that is a function.
fn name_of_function(path: &str) -> String {
    let path = path.split('<').next().unwrap_or(path);
    let crate_name = path.split("::").next().unwrap_or(path);
    let function = path.rsplit("::").next().unwrap_or(path);
    format!(
        "{}.{function}",
        crate_name.strip_prefix("plana_").unwrap_or(crate_name)
    )
}

/// Two modules may each have a function of one name, so a function goes by its whole path.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SystemName {
    Function(&'static str),
    Text(String),
}
impl fmt::Display for SystemName {
    fn fmt(&self, formatter: &mut fmt::Formatter) -> fmt::Result {
        match self {
            Self::Function(path) => formatter.write_str(&name_of_function(path)),
            Self::Text(name) => formatter.write_str(name),
        }
    }
}

/// A system named in `after` and `before`: its function, or its name.
pub trait SystemRef<Kind> {
    fn system_name(self) -> SystemName;
}
pub enum ByName {}
impl SystemRef<ByName> for &str {
    fn system_name(self) -> SystemName {
        SystemName::Text(self.to_owned())
    }
}
macro_rules! function_ref {
    ($($param:ident)*) => {
        impl<Run: Fn($($param),*), $($param),*> SystemRef<fn($($param),*)> for Run {
            fn system_name(self) -> SystemName {
                SystemName::Function(type_name::<Run>())
            }
        }
    };
}
function_ref!(A);
function_ref!(A B);
function_ref!(A B C);
function_ref!(A B C D);
function_ref!(A B C D E);
function_ref!(A B C D E F);
function_ref!(A B C D E F G);
function_ref!(A B C D E F G H);
function_ref!(A B C D E F G H I);
function_ref!(A B C D E F G H I J);

impl<S: Stage> System<S> {
    pub(crate) fn new<K, Params, F: SystemFn<K, Params>>(stage: S, run: F) -> Self {
        let mut access = Access::default();
        F::declare(&mut access);
        // What a system writes it also reads, and one name is enough.
        access.reads.retain(|data| !access.writes.contains(data));
        let function = type_name::<F>();
        Self {
            name: name_of_function(function).into(),
            function,
            stage,
            after: Vec::new(),
            before: Vec::new(),
            access,
            writes_only_with: Vec::new(),
            scope_order: ScopeOrder::default(),
            before_writers_of: None,
            only_in: None,
            fault: None,
            in_pause: WhilePaused::default(),
            run: Box::new(move |world| run.run(world)),
        }
    }

    pub fn name(&self) -> &str {
        &self.name
    }
    /// For what is kept of every frame.
    pub fn shared_name(&self) -> &Arc<str> {
        &self.name
    }
    pub fn stage(&self) -> S {
        self.stage
    }

    /// For a closure, or a function that is added more than once. Other systems then name it by this text.
    pub fn named(&mut self, name: impl Into<String>) -> &mut Self {
        self.name = name.into().into();
        self
    }
    pub fn after<Kind>(&mut self, system: impl SystemRef<Kind>) -> &mut Self {
        self.after.push(system.system_name());
        self
    }
    pub fn before<Kind>(&mut self, system: impl SystemRef<Kind>) -> &mut Self {
        self.before.push(system.system_name());
        self
    }
    /// It writes only entities that have a `T`: the camera rig moves cameras, nothing else. A system that writes the
    /// same data and names no `T` means other entities, so it needs no `after` or `before`.
    pub fn writes_only_with<T: Component>(&mut self, order: ScopeOrder) -> &mut Self {
        self.writes_only_with.push(T::NAME);
        self.scope_order = order;
        self
    }
    /// It sets a `T` back to the start of the tick, before any other system of its stage writes one.
    pub fn before_writers_of<T: Component>(&mut self) -> &mut Self {
        self.before_writers_of = Some(Accessed::Component(T::NAME));
        self
    }
    /// It runs only while `holds`, which is in one of the cases. Systems without a case in common of one switch never
    /// run in the same tick, so they need no order between them.
    pub fn only_in(
        &mut self,
        switch: &'static str,
        cases: impl Into<Vec<&'static str>>,
        holds: impl Fn(&World) -> bool + 'static,
    ) -> &mut Self {
        self.only_in = Some((switch, cases.into()));
        let run = std::mem::replace(&mut self.run, Box::new(|_| {}));
        self.run = Box::new(move |world| {
            if holds(world) {
                run(world);
            }
        });
        self
    }
    /// `Scheduler::build` fails with the first of these.
    pub fn refuse(&mut self, message: impl Into<String>) -> &mut Self {
        self.fault.get_or_insert(message.into());
        self
    }
    pub fn in_pause(&mut self, in_pause: WhilePaused) -> &mut Self {
        self.in_pause = in_pause;
        self
    }

    pub(crate) fn check(&self) -> Result<()> {
        let name = &self.name;
        if let Some(fault) = &self.fault {
            bail!("system '{name}' {fault}");
        }
        if name.is_empty() || name.ends_with("{{closure}}") {
            bail!(
                "a system of the stage {} is a closure without a name: add .named(...)",
                self.stage.name()
            );
        }
        if !self.stage.rules().on_fixed_tick && self.in_pause != WhilePaused::Stops {
            bail!(
                "system '{name}' sets in_pause, but it is in the per-frame stage {}, which runs in every pause: leave \
                 in_pause out",
                self.stage.name()
            );
        }
        if !self.access.clashes.is_empty() {
            bail!(
                "system '{name}' has two parameters for {}, one of them to write: keep the one that writes",
                self.access.clashes.join(", ")
            );
        }
        Ok(())
    }
}
