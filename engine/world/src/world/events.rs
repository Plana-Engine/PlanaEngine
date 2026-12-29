//! Requests, which one system takes, and messages, which every system can read for one tick.

use std::any::{Any, TypeId};

use super::World;
use super::entities::{Entities, HOST_PEER};
use super::table::Table;
use crate::components::{NetKey, Replicated};
use crate::entity::{EntityId, EntityRef};
use crate::pool::{AnyPool, Pool};
use log::warn;
use plana_core::bits::{BitReader, BitWriter};
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldDecider, FieldFilter, FieldInfo, Reflect, TypeInfo};

pub trait Request: Reflect {}
/// Something that happened, which every system can read for one tick. What lasts belongs into a replicated field.
pub trait Message: Reflect {
    const SHARED_BY: SharedBy<Self> = SharedBy::Nobody;
}

/// Which machine of a multiplayer game writes the messages of a type for all of them. What the others write is dropped,
/// so a rule that runs on every machine writes its messages without asking where it runs. Every machine reads each
/// message once and in order, after what else its writer had decided by then. All fields are `#[field(replicated)]`.
pub enum SharedBy<T> {
    /// Each machine has messages of its own.
    Nobody,
    Host,
    /// The machine that steers this entity.
    OwnerOf(fn(&T) -> EntityRef),
}

impl<T> Clone for SharedBy<T> {
    fn clone(&self) -> Self {
        *self
    }
}
impl<T> Copy for SharedBy<T> {}

impl<T> SharedBy<T> {
    fn is_shared(&self) -> bool {
        !matches!(self, Self::Nobody)
    }
    /// The machine that may write it; `None` for each its own.
    pub(super) fn writer_of(
        &self,
        message: &T,
        entities: &Entities,
        owner_peer: impl Fn(EntityId) -> Option<u32>,
    ) -> Option<u32> {
        match self {
            Self::Nobody => None,
            Self::Host => Some(HOST_PEER),
            Self::OwnerOf(entity_of) => {
                let entity = entities.resolve(&entity_of(message));
                Some(entity.and_then(owner_peer).unwrap_or(HOST_PEER))
            }
        }
    }
}

/// A message on its way between machines.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PackedMessage {
    /// In `World::shared_message_types`.
    pub kind: usize,
    pub bits: BitWriter,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MessageFromPeer {
    Written,
    /// Another machine decides about it, or a value is not one that its field may hold.
    Refused,
    /// These are not the fields of the message.
    Broken,
}

pub struct Queue<T> {
    pub(crate) entries: Vec<T>,
    /// The first ones came from other machines.
    received: usize,
    waited_one_tick: usize,
    is_message: bool,
    pub(super) shared_by: SharedBy<T>,
    /// Fields that a warning has named, so that a request sent every tick does not fill the log.
    warned_fields: Vec<&'static str>,
    warned_of_unshared: bool,
}

pub(crate) trait AnyQueue: Any {
    fn info(&self) -> &'static TypeInfo;
    fn is_message(&self) -> bool;
    fn clear(&mut self);
    fn push_json(&mut self, fields: &Json) -> Result<()>;
    fn to_json(&self) -> Vec<Json>;
    fn clone_box(&self) -> Box<dyn AnyQueue>;
    /// Drops what waited for a whole tick already, and returns how many that were.
    fn end_tick(&mut self) -> usize;
    /// Whether every machine of a multiplayer game reads its messages.
    fn is_shared(&self) -> bool;
    fn pack_written_here(&self) -> Vec<BitWriter>;
    /// Drops the message unless `may_write` agrees to its `SharedBy::writer_of`.
    fn take_from_peer(
        &mut self,
        reader: &mut BitReader,
        may_write: &dyn Fn(u32) -> bool,
        entities: &Entities,
        owner_peer: &dyn Fn(EntityId) -> Option<u32>,
    ) -> MessageFromPeer;
}

impl<T: Reflect> AnyQueue for Queue<T> {
    fn info(&self) -> &'static TypeInfo {
        T::info()
    }
    fn is_message(&self) -> bool {
        self.is_message
    }
    fn clear(&mut self) {
        self.entries.clear();
        self.received = 0;
        self.waited_one_tick = 0;
    }
    fn push_json(&mut self, fields: &Json) -> Result<()> {
        let mut event = T::default();
        event.patch(fields, FieldFilter::All)?;
        self.entries.push(event);
        Ok(())
    }
    fn to_json(&self) -> Vec<Json> {
        self.entries
            .iter()
            .map(|event| event.to_json(FieldFilter::Saved))
            .collect()
    }
    fn clone_box(&self) -> Box<dyn AnyQueue> {
        Box::new(Self {
            entries: self.entries.clone(),
            received: self.received,
            waited_one_tick: self.waited_one_tick,
            is_message: self.is_message,
            shared_by: self.shared_by,
            warned_fields: self.warned_fields.clone(),
            warned_of_unshared: self.warned_of_unshared,
        })
    }
    fn end_tick(&mut self) -> usize {
        let dropped = self.waited_one_tick;
        self.entries.drain(..dropped);
        self.waited_one_tick = self.entries.len();
        dropped
    }
    fn is_shared(&self) -> bool {
        self.shared_by.is_shared()
    }
    fn pack_written_here(&self) -> Vec<BitWriter> {
        let pack = |message: &T| {
            let mut bits = BitWriter::default();
            for index in 0..T::info().fields.len() {
                message.pack_field(index, &mut bits);
            }
            bits
        };
        self.entries[self.received..].iter().map(pack).collect()
    }
    fn take_from_peer(
        &mut self,
        reader: &mut BitReader,
        may_write: &dyn Fn(u32) -> bool,
        entities: &Entities,
        owner_peer: &dyn Fn(EntityId) -> Option<u32>,
    ) -> MessageFromPeer {
        let mut message = T::default();
        for index in 0..T::info().fields.len() {
            if message.unpack_field(index, reader).is_none() {
                return MessageFromPeer::Broken;
            }
        }
        let fits = |(index, field): (usize, &FieldInfo)| {
            field
                .check(&message.read_field(index, FieldFilter::All))
                .is_ok()
        };
        let writer = self.shared_by.writer_of(&message, entities, owner_peer);
        if !writer.is_some_and(may_write) || !T::info().fields.iter().enumerate().all(fits) {
            return MessageFromPeer::Refused;
        }
        self.entries.insert(self.received, message);
        self.received += 1;
        MessageFromPeer::Written
    }
}

impl<T: Request> Queue<T> {
    /// The only way in for a request that code made. One from JSON has been checked against the same limits.
    pub(crate) fn send(&mut self, mut request: T) {
        let new_fields = match request.fit_to_limits() {
            Err(error) => {
                warn!("{} was dropped: {}", T::NAME, error.message);
                return;
            }
            Ok(mut changed) => {
                changed.retain(|field| !self.warned_fields.contains(field));
                changed
            }
        };
        if !new_fields.is_empty() {
            warn!(
                "{}: brought to the limit of the field: {} (said once)",
                T::NAME,
                new_fields.join(", ")
            );
            self.warned_fields.extend(new_fields);
        }
        self.entries.push(request);
    }
}

impl<T: Reflect> Queue<T> {
    /// Drops what another machine writes.
    pub(super) fn write(
        &mut self,
        message: T,
        entities: &Entities,
        owner_peer: impl Fn(EntityId) -> Option<u32>,
    ) {
        let writer = self.shared_by.writer_of(&message, entities, &owner_peer);
        if writer.is_none_or(|writer| writer == entities.local_peer()) {
            self.entries.push(message);
        } else if let SharedBy::OwnerOf(entity_of) = self.shared_by
            && let Some(entity) = entities.resolve(&entity_of(&message))
            && owner_peer(entity).is_none()
            && !std::mem::replace(&mut self.warned_of_unshared, true)
        {
            warn!(
                "{} names entity {}, which the machines do not share, so only the host writes it: name an entity with \
                 a replicated field, such as the character (logged once)",
                T::NAME,
                entity_of(&message).id
            );
        }
    }
    pub(super) fn received(&self) -> &[T] {
        &self.entries[..self.received]
    }
    pub(crate) fn take(&mut self) -> Vec<T> {
        self.waited_one_tick = 0;
        std::mem::take(&mut self.entries)
    }
    /// For a request that makes sense once a tick: the last one counts, and a warning names it when others came before.
    pub(crate) fn take_last(&mut self) -> Option<T> {
        let mut requests = self.take();
        let last = requests.pop();
        if let (Some(last), false) = (&last, requests.is_empty()) {
            warn!(
                "{} {}s in one tick; the last one wins: {}",
                requests.len() + 1,
                T::NAME,
                last.to_json(FieldFilter::Saved).to_compact_text()
            );
        }
        last
    }
}

/// The machine that steers an entity; `None` for one that the machines do not share.
fn owner_peers(pools: &Table<dyn AnyPool>) -> impl Fn(EntityId) -> Option<u32> {
    let shared = pools.get(TypeId::of::<Replicated>());
    let shared = shared.and_then(|pool| (pool as &dyn Any).downcast_ref::<Pool<Replicated>>());
    move |entity| Some(shared?.get(entity)?.owner_peer)
}

impl World {
    fn register_queue<T: Reflect>(&mut self, is_message: bool, shared_by: SharedBy<T>) {
        let id = TypeId::of::<T>();
        if self.events.get(id).is_some() {
            return;
        }
        assert!(
            self.find_queue(T::NAME, is_message).is_none(),
            "request or message name '{}' is registered under two types: rename one",
            T::NAME
        );
        self.events.insert(
            id,
            Box::new(Queue::<T> {
                entries: Vec::new(),
                received: 0,
                waited_one_tick: 0,
                is_message,
                shared_by,
                warned_fields: Vec::new(),
                warned_of_unshared: false,
            }),
        );
    }
    pub fn register_request<T: Request>(&mut self) {
        self.register_queue::<T>(false, SharedBy::Nobody);
    }
    pub fn register_message<T: Message>(&mut self) {
        if T::SHARED_BY.is_shared() {
            for field in &T::info().fields {
                assert!(
                    field
                        .replication
                        .is_some_and(|rule| rule.decided_by == FieldDecider::Host),
                    "{}.{}: a shared message travels whole, so write #[field(replicated)] on each of its fields",
                    T::NAME,
                    field.key
                );
            }
        }
        self.register_queue::<T>(true, T::SHARED_BY);
    }

    fn queue<T: Reflect>(&self) -> Option<&Queue<T>> {
        (self.events.get(TypeId::of::<T>())? as &dyn Any).downcast_ref()
    }
    fn queue_mut<T: Reflect>(&mut self) -> Option<&mut Queue<T>> {
        (self.events.get_mut(TypeId::of::<T>())? as &mut dyn Any).downcast_mut()
    }
    fn find_queue(&self, name: &str, is_message: bool) -> Option<&dyn AnyQueue> {
        self.events
            .iter()
            .find(|queue| queue.is_message() == is_message && queue.info().name == name)
    }

    pub fn send_request<T: Request>(&mut self, request: T) {
        self.register_request::<T>();
        self.queue_mut::<T>()
            .expect("a queue that was just registered")
            .send(request);
    }
    pub fn take_requests<T: Request>(&mut self) -> Vec<T> {
        self.queue_mut::<T>().map(Queue::take).unwrap_or_default()
    }
    pub fn take_last_request<T: Request>(&mut self) -> Option<T> {
        self.queue_mut::<T>()?.take_last()
    }
    pub fn write_message<T: Message>(&mut self, message: T) {
        let owner_peer = owner_peers(&self.pools);
        let queue = self.events.get_mut(TypeId::of::<T>());
        let queue = queue.and_then(|queue| (queue as &mut dyn Any).downcast_mut::<Queue<T>>());
        let queue = queue.unwrap_or_else(|| {
            panic!(
                "{} is written before its module registered it with World::register_message",
                T::NAME
            )
        });
        queue.write(message, &self.entities, owner_peer);
    }
    pub fn messages<T: Message>(&self) -> &[T] {
        self.queue::<T>().map_or(&[], |queue| &queue.entries)
    }

    pub fn send_request_json(&mut self, name: &str, fields: &Json) -> Result<()> {
        let mut queues = self.events.iter_mut();
        let queue = queues.find(|queue| !queue.is_message() && queue.info().name == name);
        let queue =
            queue.ok_or_else(|| Error::not_found(format!("Unknown request type '{name}'")))?;
        queue.push_json(fields)
    }
    pub fn messages_to_json(&self, name: &str) -> Result<Json> {
        let queue = self.find_queue(name, true);
        let queue =
            queue.ok_or_else(|| Error::not_found(format!("Unknown message type '{name}'")))?;
        Ok(Json::Array(queue.to_json()))
    }

    fn queues_by_name(&self, is_message: bool) -> Vec<&dyn AnyQueue> {
        let mut queues: Vec<_> = self
            .events
            .iter()
            .filter(|queue| queue.is_message() == is_message)
            .collect();
        queues.sort_by_key(|queue| queue.info().name);
        queues
    }
    pub fn request_types(&self) -> Vec<&'static TypeInfo> {
        self.queues_by_name(false)
            .iter()
            .map(|queue| queue.info())
            .collect()
    }
    pub fn message_types(&self) -> Vec<&'static TypeInfo> {
        self.queues_by_name(true)
            .iter()
            .map(|queue| queue.info())
            .collect()
    }

    /// Every request no system has taken yet, as its name and fields.
    pub fn waiting_requests_to_json(&self) -> Json {
        let entries = |queue: &&dyn AnyQueue| {
            let name = queue.info().name;
            queue
                .to_json()
                .into_iter()
                .map(move |fields| json_object! { "request": name, "fields": fields })
        };
        Json::Array(
            self.queues_by_name(false)
                .iter()
                .flat_map(entries)
                .collect(),
        )
    }

    /// The messages that all machines share, numbered the same way on every machine that runs the same game.
    pub fn shared_message_types(&self) -> Vec<&'static TypeInfo> {
        self.shared_queues().iter().map(|(_, info)| *info).collect()
    }
    fn shared_queues(&self) -> Vec<(TypeId, &'static TypeInfo)> {
        let mut shared: Vec<_> = self
            .events
            .ids()
            .filter_map(|(id, place)| {
                let queue = self.events.at(place);
                queue.is_shared().then(|| (id, queue.info()))
            })
            .collect();
        shared.sort_by_key(|(_, info)| info.name);
        shared
    }
    /// What this machine tells the others about the tick.
    pub fn pack_written_messages(&self, _key: &NetKey) -> Vec<PackedMessage> {
        let shared = self.shared_queues().into_iter().enumerate();
        shared
            .filter_map(|(kind, (id, _))| Some((kind, self.events.get(id)?)))
            .flat_map(|(kind, queue)| {
                let messages = queue.pack_written_here().into_iter();
                messages.map(move |bits| PackedMessage { kind, bits })
            })
            .collect()
    }
    /// `from_peer` is the machine that sent it: a guest speaks only for itself, the host for everyone.
    pub fn write_message_from_peer(
        &mut self,
        _key: &NetKey,
        from_peer: u32,
        kind: usize,
        reader: &mut BitReader,
    ) -> MessageFromPeer {
        let Some(&(id, _)) = self.shared_queues().get(kind) else {
            return MessageFromPeer::Broken;
        };
        let owner_peer = owner_peers(&self.pools);
        let may_write = |writer| from_peer == HOST_PEER || writer == from_peer;
        self.events
            .get_mut(id)
            .map_or(MessageFromPeer::Broken, |queue| {
                queue.take_from_peer(reader, &may_write, &self.entities, &owner_peer)
            })
    }

    pub fn clear_messages(&mut self) {
        self.events
            .iter_mut()
            .filter(|queue| queue.is_message())
            .for_each(AnyQueue::clear);
    }

    /// Drops the requests that nobody took in a whole tick, and returns how many of each type, by name.
    pub fn end_request_tick(&mut self) -> Vec<(&'static str, usize)> {
        let requests = self.events.iter_mut().filter(|queue| !queue.is_message());
        let mut dropped: Vec<_> = requests
            .map(|queue| (queue.info().name, queue.end_tick()))
            .collect();
        dropped.retain(|&(_, count)| count > 0);
        dropped.sort_unstable();
        dropped
    }
}
