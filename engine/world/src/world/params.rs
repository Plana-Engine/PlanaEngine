//! What a system takes as its parameters. The parameters are also its declared access: the scheduler reads from them
//! what the system reads and writes, and the compiler keeps the system from anything else.

use std::any::{Any, TypeId};
use std::cell::RefCell;
use std::ops::{Deref, DerefMut};

use super::commands::{CommandQueue, Commands};
use super::events::{AnyQueue, Message, Queue, Request};
use super::resources::{AnyResource, Data, Engine, Resource, Service};
use super::table::Loans;
use super::{Entities, World};
use crate::changes::Changing;
use crate::components::Replicated;
use crate::entity::EntityId;
use crate::pool::{AnyPool, OpenedBy};
use crate::query::Query;
use crate::system::{Access, Accessed};
use crate::time::FixedTime;
use plana_core::random::RandomStream;
use plana_core::uuid::Uuid;
pub use plana_derive::SystemParam;

/// The world while its parts are lent out.
pub struct WorldParts<'w> {
    pub(crate) entities: &'w Entities,
    pub(crate) scene_name: &'w str,
    pub(crate) commands: &'w RefCell<CommandQueue>,
    pub(crate) pools: Loans<'w, dyn AnyPool>,
    pub(crate) resources: Loans<'w, dyn AnyResource>,
    pub(crate) events: Loans<'w, dyn AnyQueue>,
}

/// A parameter of a system of the module that holds a `K`.
#[diagnostic::on_unimplemented(
    message = "`{Self}` cannot be a parameter of this system",
    note = "engine state is written only by systems of the module that holds its key"
)]
pub trait SystemParam<K> {
    type Item<'w>;
    fn declare(access: &mut Access);
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Item<'w>;
}

impl<K> SystemParam<K> for &Entities {
    type Item<'w> = &'w Entities;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> &'w Entities {
        parts.entities
    }
}

pub struct SceneName<'w>(pub &'w str);
impl<K> SystemParam<K> for SceneName<'_> {
    type Item<'w> = SceneName<'w>;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> SceneName<'w> {
        SceneName(parts.scene_name)
    }
}

/// A resource to read, tunings included.
pub struct Res<'w, T>(&'w T);
/// A resource to write.
pub struct ResMut<'w, T>(&'w mut T);
/// An engine service to read.
pub struct Srv<'w, T>(&'w T);
/// An engine service to change.
pub struct SrvMut<'w, T>(&'w mut T);

macro_rules! deref {
    ($($type:ident)*, mut $($mutable:ident)*) => {
        $(impl<T> Deref for $type<'_, T> {
            type Target = T;
            fn deref(&self) -> &T {
                self.0
            }
        })*
        $(impl<T> DerefMut for $mutable<'_, T> {
            fn deref_mut(&mut self) -> &mut T {
                self.0
            }
        })*
    };
}
deref!(Res ResMut Srv SrvMut, mut ResMut SrvMut);
/// For a parameter struct that is also made outside systems.
impl<'w, T> From<&'w T> for Res<'w, T> {
    fn from(resource: &'w T) -> Self {
        Self(resource)
    }
}

macro_rules! resource_param {
    ($param:ident, $trait:path, $holder:ident, $name:ident, $lend:ident) => {
        impl<K, T: $trait> SystemParam<K> for Option<$param<'_, T>> {
            type Item<'w> = Option<$param<'w, T>>;
            fn declare(access: &mut Access) {
                access.$lend(Accessed::Resource(T::$name));
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Item<'w> {
                let found = parts.resources.$lend(TypeId::of::<$holder<T>>(), T::$name)?;
                resource_param!(@cast $lend, found, $holder<T>).map(|held| $param(resource_param!(@field $lend, held)))
            }
        }
        impl<K, T: $trait> SystemParam<K> for $param<'_, T> {
            type Item<'w> = $param<'w, T>;
            fn declare(access: &mut Access) {
                <Option<Self> as SystemParam<K>>::declare(access);
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Item<'w> {
                <Option<Self> as SystemParam<K>>::take(parts)
                    .unwrap_or_else(|| panic!("resource '{}' is not in this World", T::$name))
            }
        }
    };
    (@cast read, $found:ident, $type:ty) => { ($found as &'w dyn Any).downcast_ref::<$type>() };
    (@cast write, $found:ident, $type:ty) => { ($found as &'w mut dyn Any).downcast_mut::<$type>() };
    (@field read, $held:ident) => { &$held.0 };
    (@field write, $held:ident) => { &mut $held.0 };
}
resource_param!(Res, Resource, Data, RESOURCE_NAME, read);
resource_param!(ResMut, Resource<Key: OpenedBy<K>>, Data, RESOURCE_NAME, write);
resource_param!(Srv, Service, Engine, SERVICE_NAME, read);
resource_param!(SrvMut, Service<Key: OpenedBy<K>>, Engine, SERVICE_NAME, write);

/// The messages that were written since the tick began.
pub struct Messages<'w, T>(&'w [T]);
impl<'w, T> Deref for Messages<'w, T> {
    type Target = [T];
    fn deref(&self) -> &'w [T] {
        self.0
    }
}
impl<'w, T> From<&'w [T]> for Messages<'w, T> {
    fn from(messages: &'w [T]) -> Self {
        Self(messages)
    }
}
pub struct MessageWriter<'w, T> {
    queue: &'w mut Queue<T>,
    entities: &'w Entities,
    steering: Steering<'w>,
}
impl<T: Message> MessageWriter<'_, T> {
    /// Does nothing where another machine writes it: see `Message::SHARED_BY`.
    pub fn write(&mut self, message: T) {
        let owner_peer = |entity| self.steering.owner_of(entity);
        self.queue.write(message, self.entities, owner_peer);
    }
    /// What `Received` holds, for a system that also writes such messages.
    pub fn received(&self) -> &[T] {
        self.queue.received()
    }
}
/// Only the messages that other machines wrote. They are there before any system runs, so it needs no order, also in a
/// system that runs before one that writes such messages.
pub struct Received<'w, T>(&'w [T]);
impl<'w, T> Deref for Received<'w, T> {
    type Target = [T];
    fn deref(&self) -> &'w [T] {
        self.0
    }
}
pub struct Sender<'w, T>(&'w mut Queue<T>);
impl<T: Request> Sender<'_, T> {
    pub fn send(&mut self, request: T) {
        self.0.send(request);
    }
}
/// Only one system takes a request type.
pub struct Taker<'w, T>(&'w mut Queue<T>);
impl<T: Request> Taker<'_, T> {
    pub fn take(&mut self) -> Vec<T> {
        self.0.take()
    }
    pub fn take_last(&mut self) -> Option<T> {
        self.0.take_last()
    }
}

fn find_queue<'w, T: Message>(parts: &mut WorldParts<'w>) -> Option<&'w Queue<T>> {
    let queue = parts.events.read(TypeId::of::<T>(), T::NAME)?;
    (queue as &'w dyn Any).downcast_ref()
}
fn lent_queue<'w, T: plana_core::reflect::Reflect>(parts: &mut WorldParts<'w>) -> &'w mut Queue<T> {
    let queue = parts.events.write(TypeId::of::<T>(), T::NAME);
    let queue = queue.and_then(|queue| (queue as &'w mut dyn Any).downcast_mut());
    queue.unwrap_or_else(|| panic!("{} is used before its module registered it", T::NAME))
}

impl<K, T: Message> SystemParam<K> for Messages<'_, T> {
    type Item<'w> = Messages<'w, T>;
    fn declare(access: &mut Access) {
        access.read_message(T::NAME);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Messages<'w, T> {
        Messages(find_queue(parts).map_or(&[], |queue| &queue.entries))
    }
}
impl<K, T: Message> SystemParam<K> for Received<'_, T> {
    type Item<'w> = Received<'w, T>;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> Received<'w, T> {
        Received(find_queue(parts).map_or(&[], Queue::received))
    }
}
impl<K, T: Message> SystemParam<K> for MessageWriter<'_, T> {
    type Item<'w> = MessageWriter<'w, T>;
    fn declare(access: &mut Access) {
        access.write_message(T::NAME);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> MessageWriter<'w, T> {
        MessageWriter {
            queue: lent_queue(parts),
            entities: parts.entities,
            steering: <Steering as SystemParam<K>>::take(parts),
        }
    }
}
impl<K, T: Request> SystemParam<K> for Sender<'_, T> {
    type Item<'w> = Sender<'w, T>;
    fn declare(access: &mut Access) {
        access.send(T::NAME);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Sender<'w, T> {
        Sender(lent_queue(parts))
    }
}
impl<K, T: Request> SystemParam<K> for Taker<'_, T> {
    type Item<'w> = Taker<'w, T>;
    fn declare(access: &mut Access) {
        access.take(T::NAME);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Taker<'w, T> {
        Taker(lent_queue(parts))
    }
}

impl<K, W: 'static> SystemParam<K> for Commands<'_, W> {
    type Item<'w> = Commands<'w, W>;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> Commands<'w, W> {
        Commands::new(parts.entities, parts.commands)
    }
}

/// Which entities another machine moves; here they only follow. It changes only between ticks, so it needs no order.
pub struct Steering<'w> {
    local_peer: u32,
    shared: Query<'w, &'static Replicated>,
}
impl Steering<'_> {
    /// Changes whenever `is_elsewhere` may.
    pub fn changes(&self) -> &impl Changing {
        &self.shared
    }
    pub fn is_elsewhere(&self, entity: EntityId) -> bool {
        self.shared
            .get(entity)
            .is_some_and(|shared| shared.owner_peer != self.local_peer)
    }
    /// Whether the machines of a multiplayer game all have it.
    pub fn is_shared(&self, entity: EntityId) -> bool {
        self.shared.contains(entity)
    }
    fn owner_of(&self, entity: EntityId) -> Option<u32> {
        Some(self.shared.get(entity)?.owner_peer)
    }
}
impl<K> SystemParam<K> for Steering<'_> {
    type Item<'w> = Steering<'w>;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> Steering<'w> {
        let shared = <Query<&'static Replicated> as SystemParam<K>>::take(parts);
        Steering {
            local_peer: parts.entities.local_peer,
            shared,
        }
    }
}

/// Random numbers that are the same whenever this tick runs again.
pub struct TickRandom {
    seed: u64,
    tick: u64,
}
impl TickRandom {
    pub fn stream(&self, entity: Uuid, salt: u64) -> RandomStream {
        RandomStream::from_keys(&[self.seed, self.tick, entity.high, entity.low, salt])
    }
}
impl<K> SystemParam<K> for TickRandom {
    type Item<'w> = Self;
    fn declare(access: &mut Access) {
        <Res<FixedTime> as SystemParam<K>>::declare(access);
    }
    fn take(parts: &mut WorldParts<'_>) -> Self {
        let time = <Res<FixedTime> as SystemParam<K>>::take(parts);
        Self {
            seed: parts.entities.seed,
            tick: time.tick,
        }
    }
}

macro_rules! param_tuple {
    ($($param:ident)*) => {
        impl<K, $($param: SystemParam<K>),*> SystemParam<K> for ($($param,)*) {
            type Item<'w> = ($($param::Item<'w>,)*);
            fn declare(access: &mut Access) {
                $($param::declare(access);)*
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Item<'w> {
                ($($param::take(parts),)*)
            }
        }
        impl<K, Run, $($param: SystemParam<K>),*> SystemFn<K, fn($($param),*)> for Run
        where
            Run: Fn($($param),*) + for<'w> Fn($($param::Item<'w>),*) + 'static,
        {
            fn declare(access: &mut Access) {
                $($param::declare(access);)*
            }
            #[allow(clippy::too_many_arguments, non_snake_case)]
            fn run(&self, world: &mut World) {
                // The compiler finds the arguments' types from here, not from the two `Fn`s of `Run`.
                fn call<$($param),*>(run: impl Fn($($param),*), $($param: $param),*) {
                    run($($param),*);
                }
                let mut parts = world.parts();
                $(let $param = $param::take(&mut parts);)*
                call(self, $($param),*);
            }
        }
    };
}
param_tuple!(A);
param_tuple!(A B);
param_tuple!(A B C);
param_tuple!(A B C D);
param_tuple!(A B C D E);
param_tuple!(A B C D E F);
param_tuple!(A B C D E F G);
param_tuple!(A B C D E F G H);
param_tuple!(A B C D E F G H I);
param_tuple!(A B C D E F G H I J);

/// A function whose parameters are all `SystemParam`s, or that takes the whole world.
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not a system",
    note = "its parameters are `Query`, `Res`, `ResMut`, `Messages`, `Sender`, `&Entities`, `Commands`, `TickRandom` and structs that derive `SystemParam`, such as `Players` and `Physics`",
    note = "what the engine writes can only be read (`&T` of a `..Runtime` component, `Res` of a resource of the engine): to change it, send the engine a request with `Sender`",
    note = "it has at most 10 parameters: put some of them together in a struct with `#[derive(SystemParam)]`",
    note = "a ViewModel is only for screens: a system reads the components and resources that it is made from"
)]
pub trait SystemFn<K, Params>: 'static {
    fn declare(access: &mut Access);
    fn run(&self, world: &mut World);
}

pub enum WholeWorld {}
impl<K, Run: Fn(&mut World) + 'static> SystemFn<K, WholeWorld> for Run {
    fn declare(_: &mut Access) {}
    fn run(&self, world: &mut World) {
        self(world);
    }
}
