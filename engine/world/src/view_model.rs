//! What a screen shows, made from the world by a function that only reads it.
//!
//! No system can take a `ViewModel`, so no rule of the game can depend on a screen:
//!
//! ```compile_fail,E0277
//! use plana_world::world::params::{Res, SystemFn};
//! use plana_world::{Reflect, ViewModel, pool::Open};
//!
//! #[derive(Clone, Debug, Reflect, ViewModel)]
//! struct BagViewModel {
//!     weight: String,
//! }
//! fn drop_heavy_things(bag: Res<BagViewModel>) {}
//! fn is_system<Params>(_: impl SystemFn<Open, Params>) {}
//! is_system(drop_heavy_things);
//! ```
//!
//! Nor can one be a resource, which rules could read and which would go on from frame to frame:
//!
//! ```compile_fail
//! use plana_world::{Reflect, Resource, ViewModel};
//!
//! #[derive(Clone, Debug, Reflect, Resource, ViewModel)]
//! struct BagViewModel {
//!     weight: String,
//! }
//! ```
//!
//! And the function that makes it cannot change the world:
//!
//! ```compile_fail,E0277
//! use plana_world::components::Transform;
//! use plana_world::query::Query;
//! use plana_world::world::World;
//! use plana_world::{Reflect, ViewModel};
//!
//! #[derive(Clone, Debug, Reflect, ViewModel)]
//! struct BagViewModel {
//!     weight: String,
//! }
//! fn bag_view_model(mut things: Query<&mut Transform>) -> BagViewModel {
//!     BagViewModel::default()
//! }
//! World::new(1).register_view_model(bag_view_model);
//! ```

use std::any::Any;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::rc::Rc;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect, TypeInfo};
pub use plana_derive::ViewModel;

use crate::pool::Open;
use crate::query::{OpenTo, Query, QueryFilter, ReadOnlyQueryData};
use crate::world::params::{Res, SceneName};
use crate::world::{Entities, Resource, World};

/// What screens bind. It is made anew for each frame in which an open screen shows it, so it remembers nothing: what is
/// remembered, such as the row that is selected, is a resource or a component.
pub trait ViewModel: Reflect {}

/// A parameter of the function that makes a `ViewModel`.
#[diagnostic::on_unimplemented(
    message = "`{Self}` cannot be a parameter of a function that makes a ViewModel",
    note = "it only reads: `Res`, `Option<Res>`, `Query` without `&mut`, `&Entities` and structs of them"
)]
pub trait ViewParam {
    type Item<'w>;
    fn read(world: &World) -> Self::Item<'_>;
}
impl ViewParam for &Entities {
    type Item<'w> = &'w Entities;
    fn read(world: &World) -> &Entities {
        world.entities()
    }
}
impl ViewParam for SceneName<'_> {
    type Item<'w> = SceneName<'w>;
    fn read(world: &World) -> SceneName<'_> {
        SceneName(&world.scene_name)
    }
}
impl<T: Resource> ViewParam for Option<Res<'_, T>> {
    type Item<'w> = Option<Res<'w, T>>;
    fn read(world: &World) -> Self::Item<'_> {
        world.resource().map(Res::from)
    }
}
impl<T: Resource> ViewParam for Res<'_, T> {
    type Item<'w> = Res<'w, T>;
    fn read(world: &World) -> Self::Item<'_> {
        let found = world.resource().map(Res::from);
        found.unwrap_or_else(|| panic!("resource '{}' is not in this World", T::RESOURCE_NAME))
    }
}
impl<D: ReadOnlyQueryData + OpenTo<Open>, F: QueryFilter> ViewParam for Query<'_, D, F> {
    type Item<'w> = Query<'w, D, F>;
    fn read(world: &World) -> Self::Item<'_> {
        Query::from_world(world)
    }
}

/// A function that makes a `ViewModel` and whose parameters are all `ViewParam`s.
#[diagnostic::on_unimplemented(
    message = "`{Self}` does not make a ViewModel",
    note = "it returns a struct that derives `ViewModel` and only reads: `Res`, `Query` without `&mut`, `&Entities`"
)]
pub trait ViewFn<T, Params>: 'static {
    fn view(&self, world: &World) -> T;
}
macro_rules! view_fn {
    ($($param:ident)*) => {
        impl<T, Run, $($param: ViewParam),*> ViewFn<T, fn($($param),*)> for Run
        where
            Run: Fn($($param),*) -> T + for<'w> Fn($($param::Item<'w>),*) -> T + 'static,
        {
            #[allow(clippy::too_many_arguments, non_snake_case)]
            fn view(&self, world: &World) -> T {
                // The compiler finds the arguments' types from here, not from the two `Fn`s of `Run`.
                fn call<T, $($param),*>(run: impl Fn($($param),*) -> T, $($param: $param),*) -> T {
                    run($($param),*)
                }
                $(let $param = $param::read(world);)*
                call(self, $($param),*)
            }
        }
    };
}
view_fn!(A);
view_fn!(A B);
view_fn!(A B C);
view_fn!(A B C D);
view_fn!(A B C D E);
view_fn!(A B C D E F);
view_fn!(A B C D E F G);
view_fn!(A B C D E F G H);

trait AnyViewModel: Any {
    fn read_field(&self, index: usize) -> Json;
    fn count_elements(&self, index: usize) -> usize;
    fn read_element(&self, index: usize, element: usize) -> Json;
    fn to_json(&self) -> Json;
}
impl<T: ViewModel> AnyViewModel for T {
    fn read_field(&self, index: usize) -> Json {
        Reflect::read_field(self, index, FieldFilter::All)
    }
    fn count_elements(&self, index: usize) -> usize {
        Reflect::count_elements(self, index)
    }
    fn read_element(&self, index: usize, element: usize) -> Json {
        Reflect::read_element(self, index, element, FieldFilter::All)
    }
    fn to_json(&self) -> Json {
        Reflect::to_json(self, FieldFilter::All)
    }
}

pub(crate) struct ViewModelSlot {
    info: &'static TypeInfo,
    make: Box<dyn Fn(&World) -> Rc<dyn AnyViewModel>>,
}

/// A `ViewModel` as one frame shows it.
#[derive(Clone)]
pub struct ShownViewModel(Rc<dyn AnyViewModel>);

impl ShownViewModel {
    pub fn read_field(&self, index: usize) -> Json {
        self.0.read_field(index)
    }
    /// Of an array.
    pub fn count_elements(&self, index: usize) -> usize {
        self.0.count_elements(index)
    }
    pub fn read_element(&self, index: usize, element: usize) -> Json {
        self.0.read_element(index, element)
    }
}

impl World {
    pub fn register_view_model<T: ViewModel, Params, Make: ViewFn<T, Params>>(
        &mut self,
        make: Make,
    ) {
        const {
            assert!(
                size_of::<Make>() == 0,
                "a function that makes a ViewModel captures no variable: it reads the world"
            );
        }
        assert!(
            self.find_view_model(T::NAME).is_none() && self.game_resource_type(T::NAME).is_none(),
            "a screen could mean two things by '{}': rename one",
            T::NAME
        );
        self.view_models.push(ViewModelSlot {
            info: T::info(),
            make: Box::new(move |world| Rc::new(make.view(world))),
        });
    }

    fn find_view_model(&self, name: &str) -> Option<&ViewModelSlot> {
        self.view_models.iter().find(|slot| slot.info.name == name)
    }

    pub fn view_model_type(&self, name: &str) -> Option<&'static TypeInfo> {
        self.find_view_model(name).map(|slot| slot.info)
    }
    pub fn view_model_types(&self) -> Vec<&'static TypeInfo> {
        self.view_models.iter().map(|slot| slot.info).collect()
    }

    fn make_view(&self, slot: &ViewModelSlot) -> Rc<dyn AnyViewModel> {
        assert!(
            !self.is_running_system.get(),
            "a system asked for '{}': rules read the components and resources that it is made from",
            slot.info.name
        );
        (slot.make)(self)
    }
    /// A screen can open at any time, so the function that makes a `ViewModel` works on any world, also an empty one.
    pub fn check_view_models(&self) {
        for slot in &self.view_models {
            self.make_view(slot);
        }
    }
    /// As a screen would show it now, for tests and tools.
    pub fn view<T: ViewModel>(&self) -> Option<T> {
        let made: Rc<dyn Any> = self.make_view(self.find_view_model(T::NAME)?);
        made.downcast_ref::<T>().cloned()
    }
    pub fn make_view_model(&self, name: &str) -> Option<ShownViewModel> {
        let slot = self.find_view_model(name)?;
        Some(ShownViewModel(self.make_view(slot)))
    }
    /// All, also those that no open screen shows. One whose function panics has the text of the panic instead.
    pub fn view_models_to_json(&self) -> Json {
        let made = |slot: &ViewModelSlot| {
            let shown = catch_unwind(AssertUnwindSafe(|| self.make_view(slot).to_json()));
            let shown = shown.unwrap_or_else(|panic| {
                let text = panic.downcast_ref::<String>().map(String::as_str);
                let text = text.or_else(|| panic.downcast_ref::<&str>().copied());
                json_object! { "panicked": text.unwrap_or_default() }
            });
            (slot.info.name.to_owned(), shown)
        };
        Json::Object(self.view_models.iter().map(made).collect())
    }
}
