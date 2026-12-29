//! What each interactor could do this tick. The engine lists it, the rules of the game narrow it, and then the engine
//! picks what a player sees and answers what a character asks for.

use std::panic::Location;

use plana_core::string_id::StringId;
use plana_world::Resource;
use plana_world::components::GameplayKey;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::pool::GameReadable;
use plana_world::query::Query;
use plana_world::system::Access;
use plana_world::world::params::{ResMut, SystemParam, WorldParts};

use super::{InteractionAskMessage, InteractionAvailability, InteractionOptionItem};

#[derive(Clone)]
pub(super) struct Judged {
    pub option: InteractionOptionItem,
    pub requires_line_of_sight: bool,
    /// Where the rule stands that narrowed it, for the log.
    pub refused_at: Option<&'static Location<'static>>,
}

impl Judged {
    pub fn is_available(&self) -> bool {
        self.option.availability == InteractionAvailability::Available
    }
}

/// What a target offers one interactor.
#[derive(Clone)]
pub(super) struct Pair {
    pub user: EntityId,
    pub target: EntityId,
    /// The player of the interactor could mean it: it is looked at, or near. `None` for a target that was only asked for.
    pub closeness: Option<f32>,
    pub offers: Vec<Judged>,
}

impl Pair {
    pub fn find(&self, action: StringId) -> Option<&Judged> {
        self.offers
            .iter()
            .find(|offer| offer.option.action == action)
    }
}

#[derive(Clone)]
pub(super) struct Asked {
    pub user: EntityId,
    pub target: EntityId,
    pub action: Option<StringId>,
}

/// Made anew each tick.
#[derive(Clone, Default, Resource)]
#[resource(key = GameplayKey)]
pub struct TickOffers {
    pub(super) pairs: Vec<Pair>,
    pub(super) requests: Vec<Asked>,
    /// What other machines asked and ended.
    pub(super) asks: Vec<InteractionAskMessage>,
    pub(super) ends: Vec<Ended>,
}

/// An ask that the host is done with.
#[derive(Clone)]
pub(super) struct Ended {
    pub interactor: EntityRef,
    pub target: EntityRef,
    pub action: StringId,
}

impl TickOffers {
    pub(super) fn find(&self, user: EntityId, target: EntityId) -> Option<&Pair> {
        self.pairs
            .iter()
            .find(|pair| pair.user == user && pair.target == target)
    }
}

/// What characters could do now with the entities that have a `T`, for a rule of the game. Players and NPCs come here
/// alike.
pub struct Offers<'w, T: GameReadable> {
    tick: ResMut<'w, TickOffers>,
    things: Query<'w, &'static T>,
}

impl<K, T: GameReadable> SystemParam<K> for Offers<'_, T> {
    type Item<'w> = Offers<'w, T>;
    fn declare(access: &mut Access) {
        <ResMut<TickOffers> as SystemParam<GameplayKey>>::declare(access);
        <Query<&'static T> as SystemParam<K>>::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Offers<'w, T> {
        Offers {
            tick: <ResMut<TickOffers> as SystemParam<GameplayKey>>::take(parts),
            things: <Query<&'static T> as SystemParam<K>>::take(parts),
        }
    }
}

impl<T: GameReadable> Offers<'_, T> {
    pub fn iter_mut(&mut self) -> impl Iterator<Item = Offer<'_, T>> {
        let things = &self.things;
        self.tick.pairs.iter_mut().flat_map(move |pair| {
            let Pair {
                user,
                target,
                offers,
                ..
            } = pair;
            let (user, target) = (*user, *target);
            let thing = things.get(target);
            let offers = offers.iter_mut();
            offers.filter_map(move |judged| {
                Some(Offer {
                    user,
                    target,
                    thing: thing?,
                    judged,
                })
            })
        })
    }
}

/// One action that `user` could do with `target`. A rule only narrows it, so rules need no order: the strictest one
/// holds.
pub struct Offer<'a, T> {
    /// The character
    pub user: EntityId,
    pub target: EntityId,
    /// The component of the target that the rule is about
    pub thing: &'a T,
    judged: &'a mut Judged,
}

impl<T> Offer<'_, T> {
    pub fn action(&self) -> &'static str {
        self.judged.option.action.text()
    }

    /// The character cannot do it and does not see it.
    #[track_caller]
    pub fn hide(&mut self) {
        self.narrow(InteractionAvailability::Hidden, "");
    }

    /// The character sees it with the reason, a key of the string table, but cannot do it.
    #[track_caller]
    pub fn disable(&mut self, reason: &str) {
        self.narrow(InteractionAvailability::Disabled, reason);
    }

    /// Another name for the same action, a key of the string table.
    pub fn set_prompt(&mut self, prompt: &str) {
        prompt.clone_into(&mut self.judged.option.prompt);
    }

    /// How long it takes this character, in place of the action's duration_sec: a medkit revives faster.
    pub fn set_duration(&mut self, sec: f32) {
        self.judged.option.duration_sec = sec.max(0.0);
    }

    #[track_caller]
    fn narrow(&mut self, to: InteractionAvailability, reason: &str) {
        if to > self.judged.option.availability {
            self.judged.option.availability = to;
            reason.clone_into(&mut self.judged.option.disabled_reason);
            self.judged.refused_at = Some(Location::caller());
        }
    }
}
