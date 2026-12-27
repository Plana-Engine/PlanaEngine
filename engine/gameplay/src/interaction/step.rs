//! The interactions of a tick: slots, what each interactor is offered, and what it starts, goes on with or completes.

use std::cmp::Reverse;

use log::{debug, warn};
use plana_core::string_id::StringId;
use plana_platform::input_actions::ResolvedInputActions;
use plana_world::SystemParam;
use plana_world::components::{GameplayKey, GlobalTransform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{MessageWriter, Res, Steering, Taker};

use super::target::{Actor, Target, Targets};
use super::{
    InteractRequest, InteractableRuntime, InteractionActionItem, InteractionAvailability,
    InteractionCancelReason, InteractionCancelRequest, InteractionCanceledMessage,
    InteractionClaimSlotRequest, InteractionInputMode, InteractionMessage, InteractionOptionItem,
    InteractionOverrideItem, InteractionReleaseSlotRequest, InteractionSlotPhase,
    InteractionSlotStateItem, Interactor, InteractorOverrides, InteractorRuntime,
};
use crate::player::{PlayerInputs, Players};

/// An action of the target as one interactor may use it now.
struct Offer {
    option: InteractionOptionItem,
    once_per_tick: bool,
    requires_line_of_sight: bool,
}

impl Offer {
    fn is_available(&self) -> bool {
        self.option.availability == InteractionAvailability::Available
    }
}

/// An action and the slot it uses, if any.
type Choice = (StringId, Option<StringId>);

/// What a target offers one interactor now, highest priority first; empty when it offers nothing or is disabled.
struct Offers {
    target: EntityRef,
    entity: Option<EntityId>,
    list: Vec<Offer>,
}

impl Offers {
    fn find(&self, (action, slot): Choice) -> Option<usize> {
        self.list
            .iter()
            .position(|offer| offer.option.action == action && offer.option.slot == slot)
    }

    /// The one selected before while the target is the same, else the first that can be used.
    fn choose(&self, previous: Option<Choice>) -> usize {
        previous
            .and_then(|previous| self.find(previous))
            .or_else(|| self.list.iter().position(Offer::is_available))
            .unwrap_or(0)
    }

    fn find_requested(&self, request: &InteractRequest) -> Option<usize> {
        self.list.iter().position(|offer| {
            offer.is_available()
                && (request.action).is_none_or(|action| action == offer.option.action)
                && (request.slot).is_none_or(|slot| Some(slot) == offer.option.slot)
        })
    }

    /// The selected one wins when several answer to the pressed input.
    fn find_pressed(&self, selected: usize, input: &ResolvedInputActions) -> Option<usize> {
        let is_pressed = |offer: &Offer| {
            let pressed = offer.option.input_action;
            offer.is_available() && pressed.is_some_and(|pressed| input.was_action_pressed(pressed))
        };
        let selected_offer = self.list.get(selected)?;
        if is_pressed(selected_offer) {
            return Some(selected);
        }
        self.list.iter().position(|offer| {
            offer.option.input_action != selected_offer.option.input_action && is_pressed(offer)
        })
    }
}

impl InteractableRuntime {
    fn free_slots_of(&mut self, interactor: EntityRef) {
        for slot in &mut self.slots {
            if slot.is_held_by(interactor) {
                slot.free();
            }
        }
    }
}

impl InteractorRuntime {
    fn selection(&self) -> Option<Choice> {
        Some((self.selected_action?, self.selected_slot))
    }

    fn show(&mut self, offers: &Offers, selected: usize) {
        let offer = offers.list.get(selected);
        self.selected_action = offer.map(|offer| offer.option.action);
        let option = match offer {
            Some(offer) => offer.option.clone(),
            None => InteractionOptionItem {
                availability: InteractionAvailability::Hidden,
                ..InteractionOptionItem::default()
            },
        };
        self.options.clear();
        self.options
            .extend(offers.list.iter().map(|offer| offer.option.clone()));
        self.focused = if offers.list.is_empty() {
            EntityRef::default()
        } else {
            offers.target
        };
        self.selected_index = selected as u32;
        self.selected_slot = option.slot;
        self.selected_availability = option.availability;
        self.prompt = option.prompt;
        self.disabled_reason = if option.availability == InteractionAvailability::Disabled {
            option.disabled_reason
        } else {
            String::new()
        };
    }

    fn reset_progress(&mut self) {
        self.in_progress = false;
        self.elapsed_sec = 0.0;
        self.duration_sec = 0.0;
        self.progress_fraction = 0.0;
        self.active_player = EntityRef::default();
        self.active_input_action = None;
        self.active_toggle_mode = false;
    }
}

/// What started an interaction.
struct Cause {
    /// Unset = nobody's player.
    player: EntityRef,
    /// `None` for a request: that runs to its end by itself.
    pressed: Option<StringId>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum AfterHold {
    StaysBusy,
    CanAct,
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Interactions<'w> {
    entities: &'w Entities,
    time: Res<'w, FixedTime>,
    steering: Steering<'w>,
    players: Players<'w>,
    inputs: Res<'w, PlayerInputs>,
    targets: Targets<'w>,
    overrides: Query<'w, &'static InteractorOverrides>,
    runtimes: Query<'w, (EntityId, &'static mut InteractableRuntime)>,
    completed: MessageWriter<'w, InteractionMessage>,
    canceled: MessageWriter<'w, InteractionCanceledMessage>,
}

impl Interactions<'_> {
    fn runtime_of(&mut self, target: &EntityRef) -> Option<&mut InteractableRuntime> {
        let target = self.entities.resolve(target)?;
        self.runtimes.get_mut(target).map(|(_, runtime)| runtime)
    }

    /// Slots follow the authored list; the slots of a disabled interactable and of a despawned user are free.
    fn sync_slots(&mut self) {
        for (entity, runtime) in &mut self.runtimes {
            runtime.actions_taken_this_tick.clear();
            let Some((_, interactable)) = self.targets.interactables.get(entity) else {
                continue;
            };
            let kept = |slot: StringId| {
                runtime
                    .slot(slot)
                    .filter(|held| self.entities.resolve(&held.user).is_some())
                    .filter(|_| interactable.enabled)
                    .cloned()
            };
            runtime.slots = (interactable.slots.iter())
                .map(|authored| {
                    kept(authored.slot).unwrap_or_else(|| InteractionSlotStateItem {
                        slot: authored.slot,
                        ..InteractionSlotStateItem::default()
                    })
                })
                .collect();
        }
    }

    fn release_slot(&mut self, request: &InteractionReleaseSlotRequest) {
        let Some(runtime) = self.runtime_of(&request.target) else {
            return;
        };
        for slot in &mut runtime.slots {
            let is_named = request.slot.is_none_or(|wanted| wanted == slot.slot);
            if is_named && slot.is_held_by(request.interactor) {
                slot.free();
            }
        }
    }

    fn claim_slot(&mut self, request: &InteractionClaimSlotRequest, is_interactor: bool) {
        let target = self.entities.resolve(&request.target);
        let interactable = target
            .and_then(|target| self.targets.interactables.find(target))
            .map(|(_, interactable)| interactable)
            .filter(|found| request.slot.is_none_or(|slot| found.slot(slot).is_some()))
            .filter(|_| is_interactor);
        let Some(interactable) = interactable else {
            warn!(
                "InteractionClaimSlotRequest dropped: '{}' needs an Interactor, and '{}' an Interactable with slot '{}'",
                request.interactor.id,
                request.target.id,
                request.slot.map_or("", StringId::text)
            );
            return;
        };
        let interactor = request.interactor;
        let Some(runtime) = self.runtime_of(&request.target) else {
            return;
        };
        let takes_any = request.slot.is_none();
        let has_one = runtime.slots.iter().any(|slot| slot.is_held_by(interactor));
        let wanted = runtime.slots.iter().position(|slot| {
            let can_take = slot.phase == InteractionSlotPhase::Free || slot.is_held_by(interactor);
            can_take && (takes_any || Some(slot.slot) == request.slot)
        });
        if let Some(wanted) = wanted
            && interactable.enabled
            && !(takes_any && has_one)
        {
            runtime.free_slots_of(interactor);
            runtime.slots[wanted].hold(InteractionSlotPhase::Claimed, interactor);
        }
    }

    fn cancel(
        &mut self,
        interactor: EntityRef,
        focus: &mut InteractorRuntime,
        reason: InteractionCancelReason,
    ) {
        let slot = self
            .runtime_of(&focus.focused)
            .and_then(|runtime| runtime.slot_of_action(focus.selected_slot))
            .filter(|slot| slot.phase == InteractionSlotPhase::Claimed)
            .filter(|slot| slot.is_held_by(interactor));
        if let Some(slot) = slot {
            slot.free();
        }
        if let Some((action, slot)) = focus.selection() {
            self.canceled.write(InteractionCanceledMessage {
                player: focus.active_player,
                interactor,
                target: focus.focused,
                action,
                slot,
                reason,
            });
        }
        focus.reset_progress();
    }

    /// One for the exact slot wins over one that names no slot.
    fn override_of(
        &self,
        actor: &Actor,
        target: EntityId,
        authored: &InteractionActionItem,
    ) -> Option<&InteractionOverrideItem> {
        let given = self.overrides.get(actor.entity)?;
        if self.entities.resolve(&given.target) != Some(target) {
            return None;
        }
        let for_slot = |slot: Option<StringId>| {
            (given.overrides.iter())
                .find(move |item| item.action == authored.action && item.slot == slot)
        };
        for_slot(authored.slot).or_else(|| for_slot(None))
    }

    /// `None` when the action is not to be shown at all: hidden, already taken this tick, or without its slot.
    fn offer_action(
        &self,
        actor: &Actor,
        target: &Target,
        runtime: &InteractableRuntime,
        authored: &InteractionActionItem,
    ) -> Option<Offer> {
        let is_taken =
            authored.once_per_tick && (runtime.actions_taken_this_tick).contains(&authored.action);
        if authored.action.is_empty() || is_taken {
            return None;
        }
        let toggles = actor.settings.toggle_sustained_interactions && authored.duration_sec > 0.0;
        let mut option = InteractionOptionItem {
            action: authored.action,
            slot: authored.slot,
            input_action: authored.input_action,
            prompt: authored.prompt.clone(),
            disabled_reason: authored.disabled_reason.clone(),
            availability: authored.availability,
            priority: authored.priority,
            duration_sec: authored.duration_sec,
            input_mode: if toggles {
                InteractionInputMode::Toggle
            } else {
                authored.input_mode
            },
        };
        let replace = |text: &mut String, other: &str| {
            if !other.is_empty() {
                other.clone_into(text);
            }
        };
        if let Some(given) = self.override_of(actor, target.entity, authored) {
            option.availability = given.availability.unwrap_or(option.availability);
            replace(&mut option.prompt, &given.prompt);
            replace(&mut option.disabled_reason, &given.disabled_reason);
        }
        if option.availability == InteractionAvailability::Hidden {
            return None;
        }
        if let Some(slot) = authored.slot {
            let definition = target.settings.slot(slot)?;
            let state = runtime.slot(slot)?;
            let is_free = state.phase == InteractionSlotPhase::Free;
            if !is_free && !state.is_held_by(self.entities.make_ref(actor.entity)) {
                option.availability = InteractionAvailability::Disabled;
                replace(&mut option.disabled_reason, &definition.busy_reason);
            }
        }
        Some(Offer {
            option,
            once_per_tick: authored.once_per_tick,
            requires_line_of_sight: authored.requires_line_of_sight,
        })
    }

    fn offers_of(&self, actor: &Actor, target: &EntityRef) -> Offers {
        let entity = self.entities.resolve(target);
        let list = || {
            let target = self.targets.find_enabled(entity?)?;
            let (_, runtime) = self.runtimes.get(target.entity)?;
            let mut list: Vec<_> = (target.settings.actions.iter())
                .filter_map(|authored| self.offer_action(actor, &target, runtime, authored))
                .collect();
            list.sort_by_key(|offer| Reverse(offer.option.priority));
            Some(list)
        };
        Offers {
            target: *target,
            entity,
            list: list().unwrap_or_default(),
        }
    }

    fn can_reach(&self, actor: &Actor, target: Option<EntityId>, offer: &Offer) -> bool {
        let target = target.and_then(|target| self.targets.find_enabled(target));
        target.is_some_and(|target| {
            target.distance_m(actor) <= target.reach_m(actor)
                && (!offer.requires_line_of_sight || target.is_seen_by(actor))
        })
    }

    fn complete(
        &mut self,
        actor: &Actor,
        target: EntityRef,
        offer: &Offer,
        player: EntityRef,
        focus: &mut InteractorRuntime,
    ) {
        let interactor = self.entities.make_ref(actor.entity);
        let (action, slot) = (offer.option.action, offer.option.slot);
        let definition = (self.entities.resolve(&target))
            .and_then(|target| self.targets.interactables.find(target))
            .and_then(|(_, interactable)| interactable.slot(slot?));
        let Some(runtime) = self.runtime_of(&target) else {
            return;
        };
        if offer.once_per_tick {
            runtime.actions_taken_this_tick.push(action);
        }
        if let Some(state) = runtime.slot_of_action(slot) {
            if definition.is_some_and(|definition| definition.hold_after_complete) {
                state.hold(InteractionSlotPhase::Occupied, interactor);
            } else if state.is_held_by(interactor) {
                state.free();
            }
        }
        self.completed.write(InteractionMessage {
            player,
            interactor,
            target,
            action,
            slot,
        });
        focus.reset_progress();
        if !self.steering.is_elsewhere(actor.entity) {
            focus.completed_count = focus.completed_count.wrapping_add(1);
            focus.completed_target = target;
            focus.completed_action = Some(action);
            focus.completed_slot = slot;
        }
        focus.announced_count = Some(focus.completed_count);
    }

    /// Adds the tick to the held action and completes it at its duration.
    fn advance(
        &mut self,
        actor: &Actor,
        target: EntityRef,
        held: &Offer,
        focus: &mut InteractorRuntime,
    ) {
        const COMPLETION_TOLERANCE_SEC: f32 = 1.0e-5;
        focus.elapsed_sec = (focus.elapsed_sec + self.time.delta_sec).min(focus.duration_sec);
        if focus.elapsed_sec + COMPLETION_TOLERANCE_SEC >= focus.duration_sec {
            self.complete(actor, target, held, focus.active_player, focus);
        } else {
            focus.progress_fraction = focus.elapsed_sec / focus.duration_sec;
        }
    }

    /// Starts one of the offers if the interactor reaches the target.
    fn try_start(
        &mut self,
        actor: &Actor,
        offers: &Offers,
        chosen: usize,
        cause: &Cause,
        focus: &mut InteractorRuntime,
    ) -> bool {
        let offer = &offers.list[chosen];
        if !self.can_reach(actor, offers.entity, offer) {
            return false;
        }
        focus.show(offers, chosen);
        let interactor = self.entities.make_ref(actor.entity);
        let slot = self
            .runtime_of(&offers.target)
            .and_then(|runtime| runtime.slot_of_action(offer.option.slot))
            .filter(|slot| slot.phase == InteractionSlotPhase::Free);
        if let Some(slot) = slot {
            slot.hold(InteractionSlotPhase::Claimed, interactor);
        }
        if offer.option.duration_sec <= 0.0 {
            self.complete(actor, offers.target, offer, cause.player, focus);
            return true;
        }
        focus.candidate = offers.target;
        focus.in_progress = true;
        focus.elapsed_sec = 0.0;
        focus.duration_sec = offer.option.duration_sec;
        focus.active_player = cause.player;
        focus.active_input_action = cause.pressed;
        focus.active_toggle_mode = offer.option.input_mode == InteractionInputMode::Toggle;
        self.advance(actor, offers.target, offer, focus);
        true
    }

    /// Input matters only to an interaction that an input started: a requested one runs to its end by itself.
    fn find_input_cancel_reason(
        &self,
        actor: &Actor,
        focus: &InteractorRuntime,
    ) -> Option<InteractionCancelReason> {
        if !focus.active_player.is_set() {
            return None;
        }
        let player = (self.players.controlling(actor.entity))
            .filter(|(entity, _)| Some(*entity) == self.entities.resolve(&focus.active_player));
        let Some((_, player)) = player else {
            return Some(InteractionCancelReason::ControlLost);
        };
        let pressed = focus.active_input_action?;
        let input = self.inputs.for_player(player);
        if focus.active_toggle_mode {
            input
                .was_action_pressed(pressed)
                .then_some(InteractionCancelReason::Canceled)
        } else {
            (!input.is_action_down(pressed)).then_some(InteractionCancelReason::InputReleased)
        }
    }

    fn find_cancel_reason(
        &self,
        actor: &Actor,
        offers: &Offers,
        held: Option<&Offer>,
        focus: &InteractorRuntime,
    ) -> Option<InteractionCancelReason> {
        let target = offers.entity;
        if target.is_none_or(|target| self.targets.find_enabled(target).is_none()) {
            return Some(InteractionCancelReason::TargetUnavailable);
        }
        let Some(held) = held.filter(|held| held.is_available()) else {
            return Some(InteractionCancelReason::ConditionFailed);
        };
        if !self.can_reach(actor, target, held) {
            return Some(InteractionCancelReason::OutOfReach);
        }
        self.find_input_cancel_reason(actor, focus)
    }

    /// Runs one tick of the interaction in progress. The press that stops a toggled one must not start it again, so
    /// that interactor stays busy for the rest of the tick.
    fn step_held(&mut self, actor: &Actor, focus: &mut InteractorRuntime) -> AfterHold {
        let interactor = self.entities.make_ref(actor.entity);
        let offers = self.offers_of(actor, &focus.focused);
        let held = focus.selection().and_then(|held| offers.find(held));
        if self.time.is_paused() {
            if actor.settings.cancel_on_pause {
                self.cancel(interactor, focus, InteractionCancelReason::Paused);
                return AfterHold::CanAct;
            }
            if let Some(held) = held {
                focus.show(&offers, held);
            }
            return AfterHold::StaysBusy;
        }
        let held_offer = held.map(|held| &offers.list[held]);
        if let Some(reason) = self.find_cancel_reason(actor, &offers, held_offer, focus) {
            self.cancel(interactor, focus, reason);
            return if reason == InteractionCancelReason::Canceled {
                AfterHold::StaysBusy
            } else {
                AfterHold::CanAct
            };
        }
        if let Some(held) = held {
            focus.show(&offers, held);
            self.advance(actor, offers.target, &offers.list[held], focus);
        }
        if focus.in_progress {
            AfterHold::StaysBusy
        } else {
            AfterHold::CanAct
        }
    }

    fn try_start_requested(
        &mut self,
        actor: &Actor,
        request: &InteractRequest,
        focus: &mut InteractorRuntime,
    ) -> bool {
        let offers = self.offers_of(actor, &request.target);
        let chosen = offers.find_requested(request);
        let controlling = (self.players.controlling(actor.entity))
            .map(|(player, _)| self.entities.make_ref(player));
        let cause = Cause {
            player: if request.player.is_set() {
                request.player
            } else {
                controlling.unwrap_or_default()
            },
            pressed: None,
        };
        let started =
            chosen.is_some_and(|chosen| self.try_start(actor, &offers, chosen, &cause, focus));
        if !started {
            debug!(
                "InteractRequest refused: '{}' on entity {} is {}",
                request.action.map_or("any action", StringId::text),
                request.target.id,
                if chosen.is_some() {
                    "out of reach or out of sight"
                } else {
                    "not an available action"
                }
            );
        }
        started
    }

    /// The machine that steers the interactor checked the reach. Here the interaction happens too, if the target still
    /// allows it.
    fn repeat_from_other_machine(&mut self, actor: &Actor, focus: &mut InteractorRuntime) {
        let announced = focus.announced_count.replace(focus.completed_count);
        if announced.is_none_or(|announced| announced == focus.completed_count) {
            return;
        }
        let offers = self.offers_of(actor, &focus.completed_target);
        let completed = (focus.completed_action).map(|action| (action, focus.completed_slot));
        let chosen = completed
            .and_then(|completed| offers.find(completed))
            .map(|chosen| &offers.list[chosen])
            .filter(|chosen| chosen.is_available());
        if let Some(chosen) = chosen {
            let player = (self.players.controlling(actor.entity))
                .map_or_else(EntityRef::default, |(player, _)| {
                    self.entities.make_ref(player)
                });
            self.complete(actor, offers.target, chosen, player, focus);
        }
    }

    fn step_interactor(
        &mut self,
        actor: &Actor,
        requests: &[InteractRequest],
        focus: &mut InteractorRuntime,
    ) {
        let previous_target = self.entities.resolve(&focus.focused);
        let previous = focus.selection();
        if focus.in_progress && self.step_held(actor, focus) == AfterHold::StaysBusy {
            return;
        }
        let offers = self.offers_of(actor, &focus.candidate);
        let mut selected = offers.choose(previous.filter(|_| offers.entity == previous_target));

        let is_paused = self.time.is_paused();
        let steering = (self.players.controlling(actor.entity))
            .filter(|_| !is_paused)
            .map(|(entity, player)| (entity, self.inputs.for_player(player).clone()));
        let cycles = steering.as_ref().is_some_and(|(_, input)| {
            let cycle = actor.settings.cycle_input_action;
            cycle.is_some_and(|cycle| input.was_action_pressed(cycle))
        });
        if cycles && offers.list.len() > 1 {
            selected = (selected + 1) % offers.list.len();
        }
        focus.show(&offers, selected);

        let mut started = requests.iter().any(|request| {
            self.entities.resolve(&request.interactor) == Some(actor.entity)
                && self.try_start_requested(actor, request, focus)
        });
        if !started
            && let Some((player, input)) = steering
            && let Some(pressed) = offers.find_pressed(selected, &input)
        {
            let cause = Cause {
                player: self.entities.make_ref(player),
                pressed: offers.list[pressed].option.input_action,
            };
            started = self.try_start(actor, &offers, pressed, &cause, focus);
        }
        if started && !focus.in_progress && offers.entity.is_some() {
            let after = self.offers_of(actor, &offers.target);
            let selected = after.choose(focus.selection());
            focus.show(&after, selected);
        }
    }
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Asked<'w> {
    interactions: Taker<'w, InteractRequest>,
    cancels: Taker<'w, InteractionCancelRequest>,
    claims: Taker<'w, InteractionClaimSlotRequest>,
    releases: Taker<'w, InteractionReleaseSlotRequest>,
}

pub(super) fn step_interactions(
    mut world: Interactions,
    mut asked: Asked,
    mut interactors: Query<(
        EntityId,
        &Interactor,
        &mut InteractorRuntime,
        &GlobalTransform,
    )>,
) {
    let entities = world.entities;
    world.sync_slots();
    for request in asked.releases.take() {
        world.release_slot(&request);
    }
    for request in asked.claims.take() {
        let interactor = entities.resolve(&request.interactor);
        let is_interactor = interactor.is_some_and(|entity| interactors.contains(entity));
        world.claim_slot(&request, is_interactor);
    }
    for request in asked.cancels.take() {
        let interactor = entities.resolve(&request.interactor);
        if let Some((entity, _, focus, _)) =
            interactor.and_then(|entity| interactors.get_mut(entity))
            && focus.in_progress
        {
            let interactor = entities.make_ref(entity);
            world.cancel(interactor, focus, InteractionCancelReason::Canceled);
        }
    }

    // Requests wait for the end of a pause.
    let requests = if world.time.is_paused() {
        Vec::new()
    } else {
        asked.interactions.take()
    };
    let mut in_order: Vec<_> = interactors.iter().map(|(entity, ..)| entity).collect();
    in_order.sort_by_key(|&entity| entities.uuid(entity));
    for entity in in_order {
        let Some((entity, settings, focus, place)) = interactors.get_mut(entity) else {
            continue;
        };
        let actor = Actor {
            entity,
            settings,
            place,
        };
        if world.steering.is_elsewhere(entity) {
            world.repeat_from_other_machine(&actor, focus);
        } else {
            world.step_interactor(&actor, &requests, focus);
        }
    }
}
