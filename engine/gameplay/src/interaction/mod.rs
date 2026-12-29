//! Things a character can use: doors, switches, seats. An `Interactable` offers actions, an `Interactor` finds the
//! target, and its player or an `InteractRequest` starts one of them. A game adds
//! - a rule (`GameSystems::add_interaction_rule`) where not everybody may do everything: it reads `Offers<Door>` and
//!   hides, disables or renames actions, for the players' prompt and for the requests of NPCs alike;
//! - a system that reads `InteractionMessage` and does what the action means.
//!
//! In a multiplayer game the machine that steers a character asks and the host decides. A game alone is its own host,
//! so there both happen in the same tick.

mod find;
mod offers;
mod step;
mod target;

pub use offers::{Offer, Offers};

use plana_core::bail;
use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::error::{Error, Result, ResultContext};
use plana_core::math::Vec3;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey};
use plana_world::entity::EntityRef;
use plana_world::input::actions::InputBindingsParams;
use plana_world::scheduler::Scheduler;
use plana_world::system::{System, SystemStage, WhilePaused};
use plana_world::world::resources::NoOne;
use plana_world::world::{Message, Request, SharedBy, World};
use plana_world::{Component, NamedEnum, Reflect, Resource};

/// The reasons that the engine itself gives; it has their texts.
pub const IN_USE_REASON: &str = "interaction.in_use";
pub const OUT_OF_REACH_REASON: &str = "interaction.out_of_reach";
pub const NOT_OFFERED_REASON: &str = "interaction.not_offered";
pub const BUSY_REASON: &str = "interaction.busy";

/// From the freest to the strictest, so that of several rules the strictest holds.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
pub enum InteractionAvailability {
    #[default]
    Available,
    /// Shown with the reason, but it cannot be used.
    Disabled,
    Hidden,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InteractionInputMode {
    #[default]
    Hold,
    Toggle,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InteractionProbeMode {
    #[default]
    Camera,
    CameraOrProximity,
    Proximity,
    BodyForward,
    /// Finds nothing by itself: for NPCs, which send an `InteractRequest`.
    Manual,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InteractionCancelReason {
    InputReleased,
    #[default]
    Canceled,
    OutOfReach,
    TargetUnavailable,
    ConditionFailed,
    ControlLost,
    Paused,
    /// The host did not let it start, e.g. because somebody else was faster.
    Refused,
}

/// What the machine that steers an interactor asks of the host.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InteractionAskKind {
    #[default]
    Start,
    /// Ends the action that takes time.
    Stop,
    /// Leaves what the interactor occupies.
    Release,
}

/// One affordance an interactable offers to interactors
#[derive(Clone, Debug, Reflect)]
pub struct InteractionActionItem {
    /// What it does (open, close, take, read): a name the game registered with GameTypes::interaction_action
    #[field(default = StringId::new("interact"))]
    pub action: StringId,
    /// Localization string-table key shown while this option is selected
    pub prompt: String,
    /// Player input action that triggers this option; unset = the one of PlayerCharacter::interact_with
    pub input_action: Option<StringId>,
    /// Higher priority options sort ahead and are selected first
    pub priority: i32,
    /// Zero completes at once; above zero runs over fixed ticks
    #[field(at_least = 0.0)]
    pub duration_sec: f32,
    /// Hold requires keeping the input down; Toggle runs after one press
    pub input_mode: InteractionInputMode,
    /// The user keeps the target after completing it (a seat, a turret) until an InteractionReleaseRequest
    pub stays_occupied: bool,
    /// True rejects targets blocked by solid world geometry
    #[field(default = true)]
    pub requires_line_of_sight: bool,
}

/// Somebody who is using an interactable
#[derive(Clone, Debug, Reflect)]
pub struct InteractionUserItem {
    pub user: EntityRef,
    /// False while the action still runs; true for one that stays_occupied and is completed
    pub stays: bool,
}

/// An action that an interactor asked for and that has not ended yet
#[derive(Clone, Debug, Reflect)]
pub struct InteractionAskItem {
    pub target: EntityRef,
    pub action: StringId,
    pub duration_sec: f32,
    /// Unset for a request: that runs to its end by itself
    pub input_action: Option<StringId>,
    pub toggles: bool,
    /// Set once the interactor wants to stop
    pub cancel: Option<InteractionCancelReason>,
    /// Its InteractionStartedMessage was written on this machine
    pub is_announced: bool,
    /// The host let it start; only the host knows
    pub is_running: bool,
}

macro_rules! packed_items {
    ($($type:ident { $($field:ident)* })*) => { $(
        impl Packed for $type {
            fn pack(&self, writer: &mut BitWriter, precision: f64) {
                $(self.$field.pack(writer, precision);)*
            }
            fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
                Some(Self { $($field: Packed::unpack(reader, precision)?),* })
            }
        }
    )* };
}
packed_items! {
    InteractionUserItem { user stays }
}

/// An action of the focused interactable, after the rules of the game
#[derive(Clone, Debug, Reflect)]
pub struct InteractionOptionItem {
    pub action: StringId,
    pub input_action: Option<StringId>,
    /// String-table key of the action's name
    pub prompt: String,
    /// String-table key of why it cannot be used now; empty while it can
    pub disabled_reason: String,
    pub availability: InteractionAvailability,
    pub priority: i32,
    #[field(at_least = 0.0)]
    pub duration_sec: f32,
}

/// Why an InteractRequest did nothing
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InteractionRefusalItem {
    pub target: EntityRef,
    /// Unset when the request named none
    pub action: Option<StringId>,
    /// A key of the string table: the reason that a rule of the game gave, or one of the engine's (IN_USE_REASON ...)
    pub reason: String,
}

/// World object offering one or more interaction affordances. One character uses it at a time, whatever the action, and
/// the first of a tick gets it. Several seats are several child entities, each with an Interactable of its own, which
/// need no collider
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactable {
    /// Affordances this target offers
    pub actions: Vec<InteractionActionItem>,
    /// Several characters can use it at the same time, such as a shop counter
    pub shared: bool,
    /// Farthest an interactor can stand from this target
    #[field(default = 2.0, at_least = 0.0)]
    pub max_distance_m: f32,
    /// Off disables discovery, active progress and occupancy
    #[field(default = true)]
    pub enabled: bool,
}

impl Interactable {
    /// Fails unless the game registered every action and has its input action in the bindings.
    pub fn check_actions(
        &self,
        names: &InteractionActionNames,
        bindings: &InputBindingsParams,
    ) -> Result<()> {
        for item in &self.actions {
            names.check(item.action)?;
            if let Some(input_action) = item.input_action {
                bindings
                    .check_action_name(input_action)
                    .context(format!("'Interactable' action '{}'", item.action))?;
            }
        }
        Ok(())
    }
}

/// The interaction actions of the game (GameTypes::interaction_action).
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct InteractionActionNames(Vec<StringId>);

impl InteractionActionNames {
    fn check(&self, action: StringId) -> Result<()> {
        if self.0.contains(&action) {
            return Ok(());
        }
        let known: Vec<_> = self.0.iter().map(|name| name.text()).collect();
        let problem = describe_unknown_name("interaction action", action.text(), &known);
        Err(Error::not_found(format!(
            "{problem}; a game adds its own with GameTypes::interaction_action"
        )))
    }
}

pub(crate) fn add_interaction_action_name(world: &mut World, name: &str) -> Result<()> {
    if name.is_empty() || name.contains([' ', '\t', '\n']) {
        bail!("interaction action name '{name}' is empty or has spaces (\"open\")");
    }
    let Some(names) = world.resource_mut::<InteractionActionNames>() else {
        bail!("the World has no InteractionActionNames (register_interaction_types)");
    };
    let id = StringId::new(name);
    if !names.0.contains(&id) {
        names.0.push(id);
        names.0.sort_by_key(|name| name.text());
    }
    Ok(())
}

/// Who uses an Interactable now (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Interactable)]
pub struct InteractableRuntime {
    /// The host decides it
    #[field(replicated)]
    pub users: Vec<InteractionUserItem>,
}

impl InteractableRuntime {
    pub fn is_used_by(&self, user: EntityRef) -> bool {
        self.users.iter().any(|item| item.user == user)
    }
    fn is_used_by_others_than(&self, user: EntityRef) -> bool {
        self.users.iter().any(|item| item.user != user)
    }
    fn is_occupied_by(&self, user: EntityRef) -> bool {
        self.users
            .iter()
            .any(|item| item.user == user && item.stays)
    }
    fn free(&mut self, user: EntityRef) {
        self.users.retain(|item| item.user != user);
    }
}

/// A character or actor that discovers and uses interactables
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactor {
    /// How candidates are discovered each tick (Manual for NPCs using InteractRequest)
    pub probe_mode: InteractionProbeMode,
    /// Maximum interaction distance from this interactor
    #[field(default = 2.5, at_least = 0.0)]
    pub reach_m: f32,
    /// Sphere radius used for Camera and BodyForward sweeps
    #[field(default = 0.1, at_least = 0.0)]
    pub probe_radius_m: f32,
    /// Local offset for BodyForward sweeps and line-of-sight rays; distances are measured from the body between its
    /// origin and here
    #[field(default = Vec3::Y)]
    pub probe_offset_m: Vec3,
    /// Hysteresis score bonus keeping the current proximity target across close boundaries
    #[field(default = 0.15, at_least = 0.0)]
    pub focus_stickiness_weight: f32,
    /// Optional Sensor entity gathering nearby candidates in Proximity modes
    pub proximity_sensor: Option<EntityRef>,
    /// Accessibility option turning Hold timed actions into Toggle while keeping duration_sec
    pub toggle_sustained_interactions: bool,
    /// True cancels active sustained progress when simulation pauses; false freezes it
    pub cancel_on_pause: bool,
}

/// What an Interactor looks at and does (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Interactor)]
pub struct InteractorRuntime {
    /// The target its player could use now, or uses
    pub focused: Option<EntityRef>,
    /// What the target offers this interactor, highest priority first
    pub options: Vec<InteractionOptionItem>,
    pub selected_index: u32,
    /// While above zero a press for the selected action does nothing: the one the player meant is gone
    pub selection_settles_sec: f32,
    /// Why its last request did nothing; unset once one is carried out
    pub last_refusal: Option<InteractionRefusalItem>,
    /// Of the action that takes time. Every machine counts it, also for the characters of others
    pub elapsed_sec: f32,
    /// The oldest first. The host answers each one in turn with an InteractionMessage or InteractionCanceledMessage
    pub asks: Vec<InteractionAskItem>,
}

impl InteractorRuntime {
    /// What the player can do now, or why not: `None` with nothing in front of them.
    pub fn selected(&self) -> Option<&InteractionOptionItem> {
        self.options.get(self.selected_index as usize)
    }
    /// The action that takes time and runs now.
    pub fn in_progress(&self) -> Option<&InteractionAskItem> {
        self.asks
            .last()
            .filter(|ask| ask.cancel.is_none() && ask.duration_sec > 0.0)
    }
    /// From 0 to 1; 0 while nothing runs. Right on every machine for every character.
    pub fn progress_fraction(&self) -> f32 {
        self.in_progress()
            .map_or(0.0, |ask| (self.elapsed_sec / ask.duration_sec).min(1.0))
    }
}

/// Asks an interactor (NPC, script or UI) to do an action, by the same rules as a player's press
#[derive(Clone, Debug, Reflect)]
pub struct InteractRequest {
    /// The character that does it
    pub interactor: EntityRef,
    /// The Interactable entity
    pub target: EntityRef,
    /// Unset = the first action it can do
    pub action: Option<StringId>,
}
impl Request for InteractRequest {}

/// Stops the action that an interactor is doing
#[derive(Clone, Debug, Reflect)]
pub struct InteractionCancelRequest {
    pub interactor: EntityRef,
}
impl Request for InteractionCancelRequest {}

/// An interactor leaves what it occupies: it stands up from its seat
#[derive(Clone, Debug, Reflect)]
pub struct InteractionReleaseRequest {
    pub interactor: EntityRef,
}
impl Request for InteractionReleaseRequest {}

/// An interactor began an action: the moment for its animation and sound. One InteractionMessage or
/// InteractionCanceledMessage follows
#[derive(Clone, Debug, Reflect)]
pub struct InteractionStartedMessage {
    /// The player who steers the character, if any
    pub player: Option<EntityRef>,
    pub interactor: EntityRef,
    pub target: EntityRef,
    pub action: StringId,
}
impl Message for InteractionStartedMessage {}

/// An interactor completed an action: the moment for its effect. The rules judged the start of the tick, and several
/// may complete in one tick, so what an action takes (gold, the last potion) is checked again here
#[derive(Clone, Debug, Reflect)]
pub struct InteractionMessage {
    /// The player who steers the character, if any
    #[field(replicated)]
    pub player: Option<EntityRef>,
    #[field(replicated)]
    pub interactor: EntityRef,
    #[field(replicated)]
    pub target: EntityRef,
    #[field(replicated)]
    pub action: StringId,
}
impl Message for InteractionMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::Host;
}

/// An action that began ended without its effect
#[derive(Clone, Debug, Reflect)]
pub struct InteractionCanceledMessage {
    /// The player who steers the character, if any
    #[field(replicated)]
    pub player: Option<EntityRef>,
    #[field(replicated)]
    pub interactor: EntityRef,
    #[field(replicated)]
    pub target: EntityRef,
    #[field(replicated)]
    pub action: StringId,
    #[field(replicated)]
    pub reason: InteractionCancelReason,
}
impl Message for InteractionCanceledMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::Host;
}

/// How the machine that steers an interactor tells the others what it does; games read InteractionStartedMessage
#[derive(Clone, Debug, Reflect)]
pub struct InteractionAskMessage {
    #[field(replicated)]
    pub interactor: EntityRef,
    #[field(replicated)]
    pub kind: InteractionAskKind,
    /// Of a start, like the next three
    #[field(replicated)]
    pub target: Option<EntityRef>,
    #[field(replicated)]
    pub action: Option<StringId>,
    #[field(replicated)]
    pub duration_sec: f32,
    #[field(replicated)]
    pub input_action: Option<StringId>,
    /// Of a stop
    #[field(replicated)]
    pub reason: Option<InteractionCancelReason>,
}
impl Message for InteractionAskMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::OwnerOf(|ask| ask.interactor);
}

pub fn register_interaction_types(world: &mut World) {
    world.register::<Interactable>();
    world.register::<InteractableRuntime>();
    world.register::<Interactor>();
    world.register::<InteractorRuntime>();
    world.register_request::<InteractRequest>();
    world.register_request::<InteractionCancelRequest>();
    world.register_request::<InteractionReleaseRequest>();
    world.register_message::<InteractionAskMessage>();
    world.register_message::<InteractionStartedMessage>();
    world.register_message::<InteractionMessage>();
    world.register_message::<InteractionCanceledMessage>();
    world.set_resource(InteractionActionNames::default());
    world.set_resource(offers::TickOffers::default());
}

pub fn add_interaction_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &GAMEPLAY_WRITE,
            SystemStage::Gameplay,
            find::find_interaction_offers,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &GAMEPLAY_WRITE,
            SystemStage::Gameplay,
            step::step_interactions,
        )
        .after(find::find_interaction_offers)
        .in_pause(WhilePaused::RunsInAnyPause);
}

/// A rule runs in a pause too, because the prompt stays on the screen.
pub(crate) fn place_interaction_rule(rule: &mut System) {
    rule.after(find::find_interaction_offers)
        .before(step::step_interactions)
        .in_pause(WhilePaused::RunsInAnyPause);
}
