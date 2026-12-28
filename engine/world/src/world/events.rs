//! Requests, which one system takes, and messages, which every system can read for one tick.

use std::any::{Any, TypeId};

use super::World;
use log::warn;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect, TypeInfo};

pub trait Request: Reflect {}
pub trait Message: Reflect {}

pub struct Queue<T> {
    pub(crate) entries: Vec<T>,
    waited_one_tick: usize,
    is_message: bool,
    /// Fields that a warning has named, so that a request sent every tick does not fill the log.
    warned_fields: Vec<&'static str>,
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
            waited_one_tick: self.waited_one_tick,
            is_message: self.is_message,
            warned_fields: self.warned_fields.clone(),
        })
    }
    fn end_tick(&mut self) -> usize {
        let dropped = self.waited_one_tick;
        self.entries.drain(..dropped);
        self.waited_one_tick = self.entries.len();
        dropped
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

impl World {
    fn register_queue<T: Reflect>(&mut self, is_message: bool) {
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
                waited_one_tick: 0,
                is_message,
                warned_fields: Vec::new(),
            }),
        );
    }
    pub fn register_request<T: Request>(&mut self) {
        self.register_queue::<T>(false);
    }
    pub fn register_message<T: Message>(&mut self) {
        self.register_queue::<T>(true);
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
        let queue = self.queue_mut::<T>().unwrap_or_else(|| {
            panic!(
                "{} is written before its module registered it with World::register_message",
                T::NAME
            )
        });
        queue.entries.push(message);
    }
    pub fn messages<T: Message>(&self) -> &[T] {
        self.queue::<T>().map_or(&[], |queue| &queue.entries)
    }

    pub fn send_request_json(&mut self, name: &str, fields: &Json) -> Result<()> {
        let mut queues = self.events.iter_mut();
        let queue = queues.find(|queue| !queue.is_message() && queue.info().name == name);
        let queue = queue.ok_or_else(|| {
            Error::new(
                ErrorCode::NotFound,
                format!("Unknown request type '{name}'"),
            )
        })?;
        queue.push_json(fields)
    }
    pub fn messages_to_json(&self, name: &str) -> Result<Json> {
        let queue = self.find_queue(name, true);
        let queue = queue.ok_or_else(|| {
            Error::new(
                ErrorCode::NotFound,
                format!("Unknown message type '{name}'"),
            )
        })?;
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
                .map(move |fields| json_object! { "Request": name, "Fields": fields })
        };
        Json::Array(
            self.queues_by_name(false)
                .iter()
                .flat_map(entries)
                .collect(),
        )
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
