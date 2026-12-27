//! Things a character can use: doors, switches, seats. An `Interactable` offers actions, an `Interactor` finds the
//! target, and its player or an `InteractRequest` starts one of them.

mod candidates;
mod step;
mod target;

use plana_core::angle::{Degrees, Radians};
use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_platform::input_actions::InputBindingsParams;
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey, GlobalTransform};
use plana_world::entity::EntityRef;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::{Message, Request, World};
use plana_world::{Component, NamedEnum, Reflect};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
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
pub enum InteractionSlotPhase {
    #[default]
    Free,
    /// Someone is on the way to it, or is using it for a timed action.
    Claimed,
    /// Someone sits in it until it is released.
    Occupied,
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
}

/// One affordance an interactable offers to interactors
#[derive(Clone, Debug, Reflect)]
pub struct InteractionActionItem {
    /// Name of the world action performed on completion (open, close, take, read)
    #[field(default = StringId::new("interact"))]
    pub action: StringId,
    /// Localization string-table key shown while this option is selected
    pub prompt: String,
    /// Player input action that triggers this option
    #[field(default = Some(StringId::new("interact")))]
    pub input_action: Option<StringId>,
    /// Available, Disabled (shown with DisabledReason) or Hidden
    pub availability: InteractionAvailability,
    /// Localization string-table key shown when Availability is Disabled
    pub disabled_reason: String,
    /// Higher priority options sort ahead and are selected first
    pub priority: i32,
    /// Zero completes at once; above zero runs over fixed ticks
    #[field(at_least = 0.0)]
    pub duration_sec: f32,
    /// Hold requires keeping the input down; Toggle runs after one press
    pub input_mode: InteractionInputMode,
    /// When several interactors complete this action on the same tick, only the first gets it
    pub once_per_tick: bool,
    /// True rejects targets blocked by solid world geometry
    #[field(default = true)]
    pub requires_line_of_sight: bool,
    /// Optional slot in the Interactable's Slots claimed and occupied by this action
    pub slot: Option<StringId>,
}

/// One exclusive seat or station slot on an interactable
#[derive(Clone, Debug, Reflect)]
pub struct InteractionSlotItem {
    /// Slot identifier matched by actions and slot requests
    pub slot: StringId,
    /// Anchor offset in the interactable's local coordinates
    pub local_offset_m: Vec3,
    /// Anchor yaw relative to the interactable's forward direction
    pub local_yaw_deg: Degrees,
    /// True moves the slot to Occupied on completion until released; false frees it
    pub hold_after_complete: bool,
    /// Optional string-table key shown when another interactor holds this slot
    pub busy_reason: String,
}

impl InteractionSlotItem {
    pub fn position_on(&self, target: &GlobalTransform) -> WorldPosition {
        target.transform_point3(self.local_offset_m)
    }
    pub fn rotation_on(&self, target: &GlobalTransform) -> Quat {
        let turn = Quat::from_axis_angle(Vec3::Y, Radians::from(self.local_yaw_deg).0);
        (target.rotation * turn).normalize()
    }
}

/// Live reservation state of one slot on an interactable
#[derive(Clone, Debug, Reflect)]
pub struct InteractionSlotStateItem {
    pub slot: StringId,
    pub phase: InteractionSlotPhase,
    pub user: Option<EntityRef>,
}

impl InteractionSlotStateItem {
    fn is_held_by(&self, interactor: EntityRef) -> bool {
        self.phase != InteractionSlotPhase::Free && self.user == Some(interactor)
    }
    fn hold(&mut self, phase: InteractionSlotPhase, interactor: EntityRef) {
        self.phase = phase;
        self.user = Some(interactor);
    }
    fn free(&mut self) {
        self.phase = InteractionSlotPhase::Free;
        self.user = None;
    }
}

impl Packed for InteractionSlotStateItem {
    fn pack(&self, writer: &mut BitWriter, precision: f64) {
        self.slot.pack(writer, precision);
        self.phase.pack(writer, precision);
        self.user.pack(writer, precision);
    }
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
        Some(Self {
            slot: Packed::unpack(reader, precision)?,
            phase: Packed::unpack(reader, precision)?,
            user: Packed::unpack(reader, precision)?,
        })
    }
}

/// Per-interactor availability and prompt override for one action on the candidate target
#[derive(Clone, Debug, Reflect)]
pub struct InteractionOverrideItem {
    pub action: StringId,
    /// Empty = the action at every slot
    pub slot: Option<StringId>,
    pub availability: Option<InteractionAvailability>,
    pub prompt: String,
    pub disabled_reason: String,
}

/// Evaluated visible option on the focused interactable
#[derive(Clone, Debug, Reflect)]
pub struct InteractionOptionItem {
    pub action: StringId,
    pub slot: Option<StringId>,
    pub input_action: Option<StringId>,
    pub prompt: String,
    pub disabled_reason: String,
    pub availability: InteractionAvailability,
    pub priority: i32,
    #[field(at_least = 0.0)]
    pub duration_sec: f32,
    pub input_mode: InteractionInputMode,
}

/// World object offering one or more interaction affordances and optional slots
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactable {
    /// Affordances this target offers
    pub actions: Vec<InteractionActionItem>,
    /// Optional exclusive slots for multi-user contention or seating
    pub slots: Vec<InteractionSlotItem>,
    /// Farthest an interactor can stand from this target
    #[field(default = 2.0, at_least = 0.0)]
    pub max_distance_m: f32,
    /// Off disables discovery, active progress and slot claims
    #[field(default = true)]
    pub enabled: bool,
}

impl Interactable {
    pub fn action_mut(&mut self, action: StringId) -> Option<&mut InteractionActionItem> {
        self.actions.iter_mut().find(|item| item.action == action)
    }
    /// Of the action at every slot.
    pub fn set_availability(&mut self, action: StringId, availability: InteractionAvailability) {
        for item in self.actions.iter_mut().filter(|item| item.action == action) {
            item.availability = availability;
        }
    }
    pub fn slot(&self, slot: StringId) -> Option<&InteractionSlotItem> {
        self.slots.iter().find(|item| item.slot == slot)
    }

    /// Fails unless every action's slot is one of the `slots` and its input action is in the bindings.
    pub fn check_actions(&self, bindings: &InputBindingsParams) -> Result<()> {
        for item in &self.actions {
            self.check_action(item, bindings)
                .context(format!("'Interactable' action '{}'", item.action))?;
        }
        Ok(())
    }

    fn check_action(
        &self,
        item: &InteractionActionItem,
        bindings: &InputBindingsParams,
    ) -> Result<()> {
        if let Some(slot) = item.slot.filter(|&slot| self.slot(slot).is_none()) {
            let slots: Vec<_> = self.slots.iter().map(|slot| slot.slot.text()).collect();
            let message = describe_unknown_name("slot", slot.text(), &slots);
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        match item.input_action {
            Some(input_action) => bindings.check_action_name(input_action),
            None => Ok(()),
        }
    }
}

/// Actions already taken this tick and live slot reservations of an Interactable (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Interactable)]
pub struct InteractableRuntime {
    pub actions_taken_this_tick: Vec<StringId>,
    #[field(replicated)]
    pub slots: Vec<InteractionSlotStateItem>,
}

impl InteractableRuntime {
    pub fn slot(&self, slot: StringId) -> Option<&InteractionSlotStateItem> {
        self.slots.iter().find(|item| item.slot == slot)
    }
    /// The slot an action uses; most actions use none.
    fn slot_of_action(&mut self, slot: Option<StringId>) -> Option<&mut InteractionSlotStateItem> {
        self.slots.iter_mut().find(|item| Some(item.slot) == slot)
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
    /// Local offset for BodyForward sweeps and line-of-sight rays
    #[field(default = Vec3::Y)]
    pub probe_offset_m: Vec3,
    /// Hysteresis score bonus keeping the current proximity target across close boundaries
    #[field(default = 0.15, at_least = 0.0)]
    pub focus_stickiness_weight: f32,
    /// Optional Sensor entity gathering nearby candidates in Proximity modes
    pub proximity_sensor: Option<EntityRef>,
    /// Input action that cycles among multiple options on the focused target
    #[field(default = Some(StringId::new("interact_next")))]
    pub cycle_input_action: Option<StringId>,
    /// Accessibility option turning Hold timed actions into Toggle while keeping DurationSec
    pub toggle_sustained_interactions: bool,
    /// True cancels active sustained progress when simulation pauses; false freezes it
    pub cancel_on_pause: bool,
}

/// Per-tick game overrides for the interactor's candidate target
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Interactor))]
pub struct InteractorOverrides {
    #[field(transient)]
    pub target: Option<EntityRef>,
    #[field(transient)]
    pub overrides: Vec<InteractionOverrideItem>,
}

/// Candidate, evaluated options, selection and sustained progress of an Interactor (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Interactor)]
pub struct InteractorRuntime {
    #[field(replicated(owner))]
    pub candidate: Option<EntityRef>,
    pub focused: Option<EntityRef>,
    pub options: Vec<InteractionOptionItem>,
    pub selected_index: u32,
    pub selected_action: Option<StringId>,
    pub selected_slot: Option<StringId>,
    #[field(default = InteractionAvailability::Hidden)]
    pub selected_availability: InteractionAvailability,
    pub prompt: String,
    pub disabled_reason: String,
    pub in_progress: bool,
    pub elapsed_sec: f32,
    pub duration_sec: f32,
    pub progress_fraction: f32,
    pub active_player: Option<EntityRef>,
    pub active_input_action: Option<StringId>,
    pub active_toggle_mode: bool,
    // The last completed interaction. In a multiplayer game the other machines learn of it here.
    #[field(replicated(owner))]
    pub completed_count: u32,
    #[field(replicated(owner))]
    pub completed_target: Option<EntityRef>,
    #[field(replicated(owner))]
    pub completed_action: Option<StringId>,
    #[field(replicated(owner))]
    pub completed_slot: Option<StringId>,
    // How many of them had their InteractionMessage on this machine; unset until the first tick here.
    pub announced_count: Option<u32>,
}

/// Asks an interactor (NPC, script or UI) to perform an action on a target through engine validation
#[derive(Clone, Debug, Reflect)]
pub struct InteractRequest {
    /// Optional player entity initiating the interaction
    pub player: Option<EntityRef>,
    /// Uuid of the character performing the interaction
    pub interactor: EntityRef,
    /// Uuid of the Interactable entity
    pub target: EntityRef,
    /// Action identifier; empty selects the highest-priority Available option
    pub action: Option<StringId>,
    /// Optional slot identifier on the target
    pub slot: Option<StringId>,
}
impl Request for InteractRequest {}

/// Cancels an interactor's active sustained interaction
#[derive(Clone, Debug, Reflect)]
pub struct InteractionCancelRequest {
    /// Uuid of the interactor to cancel
    pub interactor: EntityRef,
}
impl Request for InteractionCancelRequest {}

/// Claims a free slot on an interactable while an interactor approaches it
#[derive(Clone, Debug, Reflect)]
pub struct InteractionClaimSlotRequest {
    /// Uuid of the interactor claiming the slot
    pub interactor: EntityRef,
    /// Uuid of the Interactable entity
    pub target: EntityRef,
    /// Slot identifier; empty claims the first free slot
    pub slot: Option<StringId>,
}
impl Request for InteractionClaimSlotRequest {}

/// Releases claimed or occupied slot(s) held by an interactor on an interactable
#[derive(Clone, Debug, Reflect)]
pub struct InteractionReleaseSlotRequest {
    /// Uuid of the interactor releasing the slot
    pub interactor: EntityRef,
    /// Uuid of the Interactable entity
    pub target: EntityRef,
    /// Slot identifier; empty releases every slot the interactor holds on Target
    pub slot: Option<StringId>,
}
impl Request for InteractionReleaseSlotRequest {}

/// An interactor completed a validated interaction affordance on a target
#[derive(Clone, Debug, Reflect)]
pub struct InteractionMessage {
    /// Uuid of the controlling player, if any
    pub player: Option<EntityRef>,
    /// Uuid of the character that interacted
    pub interactor: EntityRef,
    /// Uuid of the interactable target
    pub target: EntityRef,
    /// Action identifier that completed
    pub action: StringId,
    /// Slot identifier used, if any
    pub slot: Option<StringId>,
}
impl Message for InteractionMessage {}

/// An active sustained interaction stopped before completion
#[derive(Clone, Debug, Reflect)]
pub struct InteractionCanceledMessage {
    pub player: Option<EntityRef>,
    pub interactor: EntityRef,
    pub target: EntityRef,
    pub action: StringId,
    pub slot: Option<StringId>,
    pub reason: InteractionCancelReason,
}
impl Message for InteractionCanceledMessage {}

pub fn register_interaction_types(world: &mut World) {
    world.register::<Interactable>();
    world.register::<InteractableRuntime>();
    world.register::<Interactor>();
    world.register::<InteractorOverrides>();
    world.register::<InteractorRuntime>();
    world.register_request::<InteractRequest>();
    world.register_request::<InteractionCancelRequest>();
    world.register_request::<InteractionClaimSlotRequest>();
    world.register_request::<InteractionReleaseSlotRequest>();
    world.register_message::<InteractionMessage>();
    world.register_message::<InteractionCanceledMessage>();
}

pub fn add_interaction_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &GAMEPLAY_WRITE,
            SystemStage::Gameplay,
            candidates::find_interaction_candidates,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &GAMEPLAY_WRITE,
            SystemStage::Gameplay,
            step::step_interactions,
        )
        .after(candidates::find_interaction_candidates)
        .in_pause(WhilePaused::RunsInAnyPause);
}
