//! A value whose copies are made in the background, while whoever has it goes on until they change it.

use std::ops::{Deref, DerefMut};
use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use plana_core::background;

struct Copy<T> {
    value: OnceLock<T>,
    /// Gone once `value` is there.
    from: Mutex<Option<Arc<Self>>>,
}

impl<T: Clone> Copy<T> {
    /// Whoever needs it first makes it, so nobody waits for a background thread that has not begun.
    fn value(&self) -> &T {
        self.value.get_or_init(|| {
            let mut from = self.from.lock().unwrap_or_else(PoisonError::into_inner);
            let from = from.take().expect("there is a value or its source");
            from.value().clone()
        })
    }
}

pub(crate) struct CopiedBeside<T: Clone + Send + Sync + 'static> {
    own: Arc<Copy<T>>,
    /// They may still need `own` as it is.
    copies: Mutex<Vec<Weak<Copy<T>>>>,
}

impl<T: Clone + Send + Sync + 'static> CopiedBeside<T> {
    pub fn new(value: T) -> Self {
        Self::of(Copy {
            value: OnceLock::from(value),
            from: Mutex::new(None),
        })
    }

    fn of(own: Copy<T>) -> Self {
        Self {
            own: Arc::new(own),
            copies: Mutex::default(),
        }
    }
}

impl<T: Clone + Send + Sync + 'static> Clone for CopiedBeside<T> {
    fn clone(&self) -> Self {
        let copy = Self::of(Copy {
            value: OnceLock::new(),
            from: Mutex::new(Some(self.own.clone())),
        });
        let weak = Arc::downgrade(&copy.own);
        let copies = self.copies.lock();
        (copies.unwrap_or_else(PoisonError::into_inner)).push(weak.clone());
        background::spawn("physics.copy_world", move || {
            if let Some(copy) = weak.upgrade() {
                copy.value();
            }
        });
        copy
    }
}

impl<T: Clone + Send + Sync + 'static> Deref for CopiedBeside<T> {
    type Target = T;

    fn deref(&self) -> &T {
        self.own.value()
    }
}

impl<T: Clone + Send + Sync + 'static> DerefMut for CopiedBeside<T> {
    fn deref_mut(&mut self) -> &mut T {
        let copies = self.copies.get_mut();
        for copy in copies.unwrap_or_else(PoisonError::into_inner).drain(..) {
            if let Some(copy) = copy.upgrade() {
                copy.value();
            }
        }
        // What this was copied from, and the thread that copied it, may still know of it.
        if Arc::get_mut(&mut self.own).is_none() {
            *self = Self::new(self.own.value().clone());
        }
        let own = Arc::get_mut(&mut self.own).and_then(|own| own.value.get_mut());
        own.expect("nobody else has it, and it is there")
    }
}
