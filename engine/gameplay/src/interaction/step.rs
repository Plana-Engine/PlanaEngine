//! What each interactor does this tick, after the rules of the game. The machine that steers a character picks and asks
//! (`choose`), the host lets it happen (`decide`), and every machine turns what happened into messages (`announce`).

use log::info;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::SystemParam;
use plana_world::components::{GameplayKey, GlobalTransform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::input::actions::ResolvedInputActions;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{MessageWriter, Res, Steering, Taker};

use super::offers::{Asked, Judged, Pair, TickOffers};
use super::target::{Actor, Targets};
use super::{
    BUSY_REASON, IN_USE_REASON, InteractableRuntime, InteractionAskItem, InteractionAvailability,
    InteractionCancelReason, InteractionCancelRequest, InteractionCanceledMessage,
    InteractionEventItem, InteractionEventKind, InteractionInputMode, InteractionMessage,
    InteractionRefusalItem, InteractionReleaseRequest, InteractionStartedMessage,
    InteractionUserItem, Interactor, InteractorRuntime, NOT_OFFERED_REASON, OUT_OF_REACH_REASON,
};
use crate::player::{PlayerInputs, Players};
use crate::player_character_input::ListenedInputs;

/// A person who presses for what they saw a moment ago does not get another action instead.
const SELECTION_SETTLES_SEC: f32 = 0.3;
/// An event that is lost with a packet comes with the next one, unless this many came after it.
const KEPT_EVENTS: usize = 16;

struct Refusal {
    /// A key of the string table.
    reason: String,
    for_log: String,
}

impl Refusal {
    fn new(reason: &str, for_log: &str) -> Self {
        Self {
            reason: reason.to_owned(),
            for_log: for_log.to_owned(),
        }
    }
    fn of_missing() -> Self {
        Self::new(NOT_OFFERED_REASON, "the target does not offer it")
    }
    /// Of an offer that a rule, or another user, has narrowed.
    fn of(offer: &Judged) -> Self {
        let given = &offer.option.disabled_reason;
        let (reason, what) = match offer.option.availability {
            InteractionAvailability::Hidden => (NOT_OFFERED_REASON, "hidden".to_owned()),
            _ => (given.as_str(), format!("disabled with '{given}'")),
        };
        let for_log = match offer.refused_at {
            Some(place) => format!("{what} by the rule at {place}"),
            None => what,
        };
        Self::new(reason, &for_log)
    }
}

impl InteractorRuntime {
    fn ask(&mut self, ask: InteractionAskItem) {
        let last = self.asks.last().map_or(0, |ask| ask.serial);
        self.elapsed_sec = 0.0;
        self.asks.push(InteractionAskItem {
            serial: last.max(self.answered_ask) + 1,
            ..ask
        });
    }

    fn stop(&mut self, reason: InteractionCancelReason) {
        if self.in_progress().is_some()
            && let Some(ask) = self.asks.last_mut()
        {
            ask.cancel = Some(reason);
        }
    }

    /// An NPC may send the same request each tick, so only another refusal than the last is logged.
    fn refuse(&mut self, target: EntityRef, action: Option<StringId>, why: Refusal) {
        let refusal = InteractionRefusalItem {
            target,
            action,
            reason: why.reason,
        };
        if self.last_refusal.as_ref() != Some(&refusal) {
            info!(
                "InteractRequest refused: '{}' on entity {}: {}",
                action.map_or("any action", StringId::text),
                target.id,
                why.for_log
            );
            self.last_refusal = Some(refusal);
        }
    }

    /// Neither the machine that steers the character nor the host.
    fn count_time_of_other(&mut self, time: &FixedTime) {
        let Some(serial) = self.in_progress().map(|ask| ask.serial) else {
            return;
        };
        if self.started_ask != serial {
            self.started_ask = serial;
            self.elapsed_sec = 0.0;
        }
        if !time.is_paused() {
            self.elapsed_sec += time.delta_sec;
        }
    }

    fn next_ask(&self) -> Option<InteractionAskItem> {
        let open = |ask: &&InteractionAskItem| ask.serial > self.answered_ask;
        self.asks.iter().find(open).cloned()
    }

    fn note(
        &mut self,
        kind: InteractionEventKind,
        ask: &InteractionAskItem,
        reason: InteractionCancelReason,
    ) {
        let Some(target) = ask.target else {
            return;
        };
        self.events.push(InteractionEventItem {
            serial: self.events.last().map_or(0, |event| event.serial) + 1,
            kind,
            target,
            action: ask.action,
            reason,
        });
    }

    /// Before the events of a tick, so that each of those is announced and sent at least once.
    fn forget_old_events(&mut self) {
        let surplus = self.events.len().saturating_sub(KEPT_EVENTS);
        self.events.drain(..surplus);
    }

    fn show(&mut self, target: Option<EntityRef>, offers: &[Judged], selected: Option<StringId>) {
        self.options.clear();
        self.options.extend(
            offers
                .iter()
                .map(|offer| &offer.option)
                .filter(|option| option.availability != InteractionAvailability::Hidden)
                .cloned(),
        );
        self.focused = target.filter(|_| !self.options.is_empty());
        let chosen = |action| {
            self.options
                .iter()
                .position(|option| option.action == action)
        };
        self.selected_index = selected.and_then(chosen).unwrap_or(0) as u32;
    }
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Interactions<'w> {
    entities: &'w Entities,
    time: Res<'w, FixedTime>,
    steering: Steering<'w>,
    players: Players<'w>,
    inputs: Res<'w, PlayerInputs>,
    listened: Res<'w, ListenedInputs>,
    targets: Targets<'w>,
    tick: Res<'w, TickOffers>,
    runtimes: Query<'w, (EntityId, &'static mut InteractableRuntime)>,
    started: MessageWriter<'w, InteractionStartedMessage>,
    completed: MessageWriter<'w, InteractionMessage>,
    canceled: MessageWriter<'w, InteractionCanceledMessage>,
}

/// What a target was used for this tick: a second character comes too late for it.
type UsedNow = Vec<(EntityId, EntityRef)>;

fn best_of<'a>(entities: &Entities, pairs: impl Iterator<Item = &'a Pair>) -> Option<&'a Pair> {
    let rank = |pair: &Pair| {
        let shown = || {
            pair.offers
                .iter()
                .filter(|offer| offer.option.availability != InteractionAvailability::Hidden)
        };
        let priority = shown().map(|offer| offer.option.priority).max()?;
        Some((shown().any(Judged::is_available), priority))
    };
    let uuid = |pair: &Pair| -> Option<Uuid> { entities.uuid(pair.target) };
    pairs
        .filter_map(|pair| Some((rank(pair)?, pair)))
        .max_by(|(rank_a, a), (rank_b, b)| {
            const TIE_TOLERANCE: f32 = 1.0e-5;
            let (near_a, near_b) = (a.closeness.unwrap_or(0.0), b.closeness.unwrap_or(0.0));
            let by_closeness = if (near_a - near_b).abs() > TIE_TOLERANCE {
                near_a.total_cmp(&near_b)
            } else {
                uuid(b).cmp(&uuid(a))
            };
            rank_a.cmp(rank_b).then(by_closeness)
        })
        .map(|(_, pair)| pair)
}

/// The selected one wins when several answer to the pressed input.
fn find_pressed<'a>(
    offers: &'a [Judged],
    selected: &Judged,
    input: &ResolvedInputActions,
) -> Option<&'a Judged> {
    let is_pressed = |offer: &Judged| {
        let pressed = offer.option.input_action;
        offer.is_available() && pressed.is_some_and(|pressed| input.was_action_pressed(pressed))
    };
    offers
        .iter()
        .find(|offer| offer.option.action == selected.option.action && is_pressed(offer))
        .or_else(|| {
            offers.iter().find(|offer| {
                offer.option.input_action != selected.option.input_action && is_pressed(offer)
            })
        })
}

impl Interactions<'_> {
    fn runtime_of(&mut self, target: EntityRef) -> Option<&mut InteractableRuntime> {
        let target = self.entities.resolve(&target)?;
        self.runtimes.get_mut(target).map(|(_, runtime)| runtime)
    }

    /// The host frees what a disabled interactable, or a user who is gone, still holds.
    fn free_abandoned(&mut self, is_interactor: impl Fn(EntityId) -> bool) {
        for (entity, runtime) in &mut self.runtimes {
            if runtime.users.is_empty() {
                continue;
            }
            let is_enabled = (self.targets.interactables.get(entity))
                .is_some_and(|(_, interactable)| interactable.enabled);
            runtime.users.retain(|item| {
                is_enabled
                    && self
                        .entities
                        .resolve(&item.user)
                        .is_some_and(&is_interactor)
            });
        }
    }

    fn free_everywhere(&mut self, user: EntityRef) {
        for (_, runtime) in &mut self.runtimes {
            if runtime.is_used_by(user) {
                runtime.free(user);
            }
        }
    }

    fn can_reach(&self, actor: &Actor, target: EntityId, offer: &Judged) -> bool {
        let target = self.targets.find_enabled(target);
        target.is_some_and(|target| {
            target.distance_m(actor) <= target.reach_m(actor)
                && (!offer.requires_line_of_sight || target.is_seen_by(actor))
        })
    }

    // The machine that steers the interactor

    fn find_cancel_reason(
        &self,
        actor: &Actor,
        ask: &InteractionAskItem,
    ) -> Option<InteractionCancelReason> {
        let target = self.entities.resolve(&ask.target);
        let pair = target.and_then(|target| self.tick.find(actor.entity, target));
        let (Some(target), Some(pair)) = (target, pair) else {
            return Some(InteractionCancelReason::TargetUnavailable);
        };
        let Some(held) = pair.find(ask.action).filter(|held| held.is_available()) else {
            return Some(InteractionCancelReason::ConditionFailed);
        };
        if !self.can_reach(actor, target, held) {
            return Some(InteractionCancelReason::OutOfReach);
        }
        // Input matters only to what an input started.
        let pressed = ask.input_action?;
        let Some(input) = self.input_of(actor.entity) else {
            return Some(InteractionCancelReason::ControlLost);
        };
        if ask.toggles {
            input
                .was_action_pressed(pressed)
                .then_some(InteractionCancelReason::Canceled)
        } else {
            (!input.is_action_down(pressed)).then_some(InteractionCancelReason::InputReleased)
        }
    }

    fn input_of(&self, entity: EntityId) -> Option<&ResolvedInputActions> {
        let (_, player) = self.players.controlling(entity)?;
        player.slot?;
        Some(self.inputs.for_player(player))
    }

    /// Goes on with the action that takes time, or finds what else to do.
    #[expect(clippy::too_many_lines)]
    fn choose(&mut self, actor: &Actor, focus: &mut InteractorRuntime) {
        let answered = focus.answered_ask;
        focus.asks.retain(|ask| ask.serial > answered);
        let is_paused = self.time.is_paused();
        if let Some(ask) = focus.in_progress().cloned() {
            let reason = if is_paused {
                (actor.settings.cancel_on_pause).then_some(InteractionCancelReason::Paused)
            } else {
                self.find_cancel_reason(actor, &ask)
            };
            let Some(reason) = reason else {
                let target = self.entities.resolve(&ask.target);
                if let Some(pair) = target.and_then(|target| self.tick.find(actor.entity, target))
                    && pair.find(ask.action).is_some()
                {
                    focus.show(ask.target, &pair.offers, Some(ask.action));
                }
                if !is_paused && !self.entities.is_host() {
                    focus.elapsed_sec += self.time.delta_sec;
                }
                self.refuse_as_busy(actor, focus);
                return;
            };
            focus.stop(reason);
            // The press that stops a toggled action must not start it again.
            if reason == InteractionCancelReason::Canceled {
                return;
            }
        }

        let tick = &*self.tick;
        let mine = || tick.pairs.iter().filter(|pair| pair.user == actor.entity);
        let previous_target = self.entities.resolve(&focus.focused);
        let previous = focus.selected().map(|option| option.action);
        let best = best_of(
            self.entities,
            mine().filter(|pair| pair.closeness.is_some()),
        );
        let offers = best.map_or(&[][..], |pair| &pair.offers);
        let shown = || {
            offers
                .iter()
                .filter(|offer| offer.option.availability != InteractionAvailability::Hidden)
        };
        let is_same_target = best.map(|pair| pair.target) == previous_target;
        let mut selected = previous
            .filter(|_| is_same_target)
            .and_then(|previous| shown().find(|offer| offer.option.action == previous))
            .or_else(|| shown().find(|offer| offer.is_available()))
            .or_else(|| shown().next());
        let was_shown = |action| focus.options.iter().any(|option| option.action == action);
        let has_jumped = is_same_target
            && selected.is_some_and(|now| {
                previous != Some(now.option.action) && was_shown(now.option.action)
            });
        focus.selection_settles_sec = if has_jumped {
            SELECTION_SETTLES_SEC
        } else {
            (focus.selection_settles_sec - self.time.delta_sec).max(0.0)
        };
        let input = self.input_of(actor.entity).filter(|_| !is_paused).cloned();
        let cycles = input.as_ref().is_some_and(|input| {
            let player = self.players.controlling(actor.entity);
            let cycle = player.and_then(|(_, it)| self.listened.for_player(it).interact_next);
            cycle.is_some_and(|cycle| input.was_action_pressed(cycle))
        });
        if cycles && let Some(now) = selected {
            selected = shown()
                .cycle()
                .skip_while(|offer| offer.option.action != now.option.action)
                .nth(1);
        }
        let target = best.and_then(|pair| self.entities.find_ref(pair.target));
        focus.show(target, offers, selected.map(|offer| offer.option.action));

        for asked in tick
            .requests
            .iter()
            .filter(|asked| asked.user == actor.entity)
        {
            let asked_target = self.entities.make_ref(asked.target);
            if focus.in_progress().is_some() {
                self.refuse_as_busy(actor, focus);
                break;
            }
            let Some(pair) = tick.find(asked.user, asked.target) else {
                continue;
            };
            let chosen = pair.offers.iter().find(|offer| match asked.action {
                Some(action) => offer.option.action == action,
                None => offer.is_available(),
            });
            match chosen {
                Some(offer) if offer.is_available() => {
                    if self.can_reach(actor, pair.target, offer) {
                        self.start(actor, pair, offer, None, focus);
                    } else {
                        let why = Refusal::new(OUT_OF_REACH_REASON, "out of reach or out of sight");
                        focus.refuse(asked_target, asked.action, why);
                    }
                }
                Some(offer) => {
                    focus.refuse(asked_target, asked.action, Refusal::of(offer));
                }
                None => {
                    focus.refuse(asked_target, asked.action, Refusal::of_missing());
                }
            }
        }
        if focus.in_progress().is_none()
            && let (Some(input), Some(pair), Some(selected)) = (input, best, selected)
            && let Some(offer) = find_pressed(offers, selected, &input)
            && (focus.selection_settles_sec <= 0.0
                || offer.option.input_action != selected.option.input_action)
            && self.can_reach(actor, pair.target, offer)
        {
            self.start(actor, pair, offer, offer.option.input_action, focus);
        }
    }

    fn refuse_as_busy(&self, actor: &Actor, focus: &mut InteractorRuntime) {
        let mut requests = self.tick.requests.iter();
        let is_mine = |asked: &&Asked| asked.user == actor.entity;
        if let Some(ask) = focus.in_progress()
            && let Some(asked) = requests.rfind(is_mine)
            && (asked.action != Some(ask.action)
                || self.entities.resolve(&ask.target) != Some(asked.target))
        {
            let why = Refusal::new(BUSY_REASON, &format!("busy with '{}'", ask.action));
            let target = self.entities.make_ref(asked.target);
            focus.refuse(target, asked.action, why);
        }
    }

    fn start(
        &self,
        actor: &Actor,
        pair: &Pair,
        offer: &Judged,
        input_action: Option<StringId>,
        focus: &mut InteractorRuntime,
    ) {
        focus.last_refusal = None;
        let action = offer.option.action;
        let toggles = actor.settings.toggle_sustained_interactions
            || (self.targets.interactables.get(pair.target)).is_some_and(|(_, interactable)| {
                interactable.actions.iter().any(|item| {
                    item.action == action && item.input_mode == InteractionInputMode::Toggle
                })
            });
        focus.ask(InteractionAskItem {
            target: self.entities.find_ref(pair.target),
            action,
            duration_sec: offer.option.duration_sec,
            input_action,
            toggles,
            ..InteractionAskItem::default()
        });
        if offer.option.duration_sec > 0.0 || pair.closeness.is_some() {
            focus.show(
                self.entities.find_ref(pair.target),
                &pair.offers,
                Some(action),
            );
        }
    }

    // The host

    /// Why the ask cannot start now, although the machine that sent it thought so.
    fn find_refusal(
        &self,
        user: EntityId,
        ask: &InteractionAskItem,
        used_now: &UsedNow,
    ) -> Result<EntityId, Refusal> {
        let pair = self
            .entities
            .resolve(&ask.target)
            .and_then(|target| self.tick.find(user, target));
        let Some(pair) = pair else {
            return Err(Refusal::new(
                NOT_OFFERED_REASON,
                "the target is gone or disabled",
            ));
        };
        let Some(offer) = pair.find(ask.action) else {
            return Err(Refusal::of_missing());
        };
        if !offer.is_available() {
            return Err(Refusal::of(offer));
        }
        let me = self.entities.make_ref(user);
        let is_shared = (self.targets.interactables.get(pair.target))
            .is_some_and(|(_, interactable)| interactable.shared);
        let was_used = used_now
            .iter()
            .any(|&(target, by)| target == pair.target && by != me);
        let is_in_use = (self.runtimes.get(pair.target))
            .is_some_and(|(_, runtime)| runtime.is_used_by_others_than(me));
        if !is_shared && (was_used || is_in_use) {
            return Err(Refusal::new(IN_USE_REASON, "somebody else was faster"));
        }
        Ok(pair.target)
    }

    fn decide(&mut self, user: EntityId, focus: &mut InteractorRuntime, used_now: &mut UsedNow) {
        let me = self.entities.make_ref(user);
        while let Some(ask) = focus.next_ask() {
            let Some(target_ref) = ask.target else {
                self.free_everywhere(me);
                focus.answered_ask = ask.serial;
                continue;
            };
            if focus.started_ask != ask.serial {
                if let Some(reason) = ask.cancel {
                    self.end(me, &ask, InteractionEventKind::Refused, reason, focus);
                    continue;
                }
                if self.time.is_paused() {
                    return;
                }
                if let Err(why) = self.find_refusal(user, &ask, used_now) {
                    focus.refuse(target_ref, Some(ask.action), why);
                    let reason = InteractionCancelReason::Refused;
                    self.end(me, &ask, InteractionEventKind::Refused, reason, focus);
                    continue;
                }
                focus.started_ask = ask.serial;
                focus.elapsed_sec = 0.0;
                focus.note(
                    InteractionEventKind::Started,
                    &ask,
                    InteractionCancelReason::default(),
                );
                if let Some(runtime) = self.runtime_of(target_ref)
                    && !runtime.is_used_by(me)
                {
                    runtime.users.push(InteractionUserItem {
                        user: me,
                        stays: false,
                    });
                }
            } else if self.time.is_paused() && ask.cancel.is_none() {
                return;
            }

            let is_offered = (self.entities.resolve(&ask.target))
                .and_then(|target| self.tick.find(user, target))
                .and_then(|pair| pair.find(ask.action))
                .is_some_and(Judged::is_available);
            let reason = ask
                .cancel
                .or((!is_offered).then_some(InteractionCancelReason::ConditionFailed));
            if let Some(reason) = reason {
                self.end(me, &ask, InteractionEventKind::Canceled, reason, focus);
                continue;
            }
            const COMPLETION_TOLERANCE_SEC: f32 = 1.0e-5;
            focus.elapsed_sec += self.time.delta_sec;
            if focus.elapsed_sec + COMPLETION_TOLERANCE_SEC < ask.duration_sec {
                return;
            }
            let reason = InteractionCancelReason::default();
            self.end(me, &ask, InteractionEventKind::Completed, reason, focus);
            if let Some(target) = self.entities.resolve(&ask.target) {
                used_now.push((target, me));
                self.stay_on(target, me, ask.action);
            }
        }
    }

    /// Also frees what an earlier host let the user begin.
    fn end(
        &mut self,
        user: EntityRef,
        ask: &InteractionAskItem,
        kind: InteractionEventKind,
        reason: InteractionCancelReason,
        focus: &mut InteractorRuntime,
    ) {
        focus.note(kind, ask, reason);
        focus.answered_ask = ask.serial;
        if let Some(runtime) = ask.target.and_then(|target| self.runtime_of(target)) {
            runtime.users.retain(|item| item.user != user || item.stays);
        }
    }

    fn stay_on(&mut self, target: EntityId, user: EntityRef, action: StringId) {
        let stays = (self.targets.interactables.get(target)).is_some_and(|(_, interactable)| {
            (interactable.actions.iter()).any(|item| item.action == action && item.stays_occupied)
        });
        if stays && let Some((_, runtime)) = self.runtimes.get_mut(target) {
            runtime.free(user);
            runtime.users.push(InteractionUserItem { user, stays });
        }
    }

    // Every machine

    fn announce(&mut self, user: EntityId, is_steered_here: bool, focus: &mut InteractorRuntime) {
        let last = focus.events.last().map_or(0, |event| event.serial);
        let announced = focus.announced_event.replace(last).unwrap_or(last);
        let interactor = self.entities.make_ref(user);
        let player =
            (self.players.controlling(user)).and_then(|(player, _)| self.entities.find_ref(player));
        // It showed the start when it asked.
        let has_shown_start = is_steered_here && !self.entities.is_host();
        for event in focus.events.iter().filter(|event| event.serial > announced) {
            let &InteractionEventItem {
                target,
                action,
                reason,
                ..
            } = event;
            let is_canceled = match event.kind {
                InteractionEventKind::Started => {
                    if !has_shown_start {
                        self.started.write(InteractionStartedMessage {
                            player,
                            interactor,
                            target,
                            action,
                        });
                    }
                    false
                }
                InteractionEventKind::Completed => {
                    self.completed.write(InteractionMessage {
                        player,
                        interactor,
                        target,
                        action,
                    });
                    false
                }
                InteractionEventKind::Canceled => true,
                InteractionEventKind::Refused => has_shown_start,
            };
            if is_canceled {
                self.canceled.write(InteractionCanceledMessage {
                    player,
                    interactor,
                    target,
                    action,
                    reason,
                });
            }
        }
    }

    /// A machine that joined shows at once what it asked the host for.
    fn announce_asks(&mut self, user: EntityId, asked_before: u32, focus: &InteractorRuntime) {
        let player =
            (self.players.controlling(user)).and_then(|(player, _)| self.entities.find_ref(player));
        for ask in focus.asks.iter().filter(|ask| ask.serial > asked_before) {
            if let Some(target) = ask.target {
                self.started.write(InteractionStartedMessage {
                    player,
                    interactor: self.entities.make_ref(user),
                    target,
                    action: ask.action,
                });
            }
        }
    }
}

#[derive(SystemParam)]
#[system_param(key = GameplayKey)]
pub(super) struct Stops<'w> {
    cancels: Taker<'w, InteractionCancelRequest>,
    releases: Taker<'w, InteractionReleaseRequest>,
}

pub(super) fn step_interactions(
    mut world: Interactions,
    mut stops: Stops,
    mut interactors: Query<(
        EntityId,
        &Interactor,
        &mut InteractorRuntime,
        &GlobalTransform,
    )>,
) {
    let entities = world.entities;
    let is_host = entities.is_host();
    if is_host {
        world.free_abandoned(|user| interactors.contains(user));
    }
    let resolve = |interactor: &EntityRef| entities.resolve(interactor);
    let canceled: Vec<_> = (stops.cancels.take().iter())
        .filter_map(|request| resolve(&request.interactor))
        .collect();
    let released: Vec<_> = (stops.releases.take().iter())
        .filter_map(|request| resolve(&request.interactor))
        .collect();

    let mut used_now = UsedNow::new();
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
        // What happened before this machine knew the interactor is no news.
        if focus.announced_event.is_none() {
            focus.announced_event = Some(focus.events.last().map_or(0, |event| event.serial));
        }
        if is_host {
            focus.forget_old_events();
        }
        let is_steered_here = !world.steering.is_elsewhere(entity);
        if is_steered_here {
            let asked_before = focus
                .asks
                .last()
                .map_or(focus.answered_ask, |ask| ask.serial);
            if canceled.contains(&entity) {
                focus.stop(InteractionCancelReason::Canceled);
            }
            if released.contains(&entity) {
                focus.stop(InteractionCancelReason::Canceled);
                focus.ask(InteractionAskItem::default());
            }
            world.choose(&actor, focus);
            if !is_host {
                world.announce_asks(entity, asked_before, focus);
            }
        } else if is_host {
            if released.contains(&entity) {
                world.free_everywhere(entities.make_ref(entity));
            }
            if canceled.contains(&entity)
                && let Some(ask) = focus.next_ask()
                && focus.started_ask == ask.serial
            {
                let reason = InteractionCancelReason::Canceled;
                let me = entities.make_ref(entity);
                world.end(me, &ask, InteractionEventKind::Canceled, reason, focus);
            }
        }
        if is_host {
            world.decide(entity, focus, &mut used_now);
        } else if !is_steered_here {
            focus.count_time_of_other(&world.time);
        }
        world.announce(entity, is_steered_here, focus);
    }
}
