//! Keeps SDL's own functions inside the shared engine library.

use std::ops::{Deref, DerefMut};

trait Holds<T> {
    fn get(&self) -> &T;
    fn get_mut(&mut self) -> &mut T;
}

struct Value<T>(T);

impl<T> Holds<T> for Value<T> {
    fn get(&self) -> &T {
        &self.0
    }

    fn get_mut(&mut self) -> &mut T {
        &mut self.0
    }
}

/// A value that is dropped by the code of the crate that made it. The compiler otherwise copies the drop of an `sdl3`
/// type into the program that uses it, which then does not link: the engine library exports no functions of SDL.
pub struct Held<T>(Box<dyn Holds<T>>);

impl<T: 'static> Held<T> {
    pub fn new(value: T) -> Self {
        Self(Box::new(Value(value)))
    }
}

impl<T> Deref for Held<T> {
    type Target = T;

    fn deref(&self) -> &T {
        self.0.get()
    }
}

impl<T> DerefMut for Held<T> {
    fn deref_mut(&mut self) -> &mut T {
        self.0.get_mut()
    }
}
