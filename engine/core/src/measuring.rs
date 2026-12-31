//! Whether somebody wants to know where the time goes. Measuring it in detail takes time in every frame, so nobody does
//! it otherwise.

use std::sync::atomic::{AtomicUsize, Ordering};

static MEASURING: AtomicUsize = AtomicUsize::new(0);

/// While one of these lives, the whole program measures.
#[derive(Debug)]
pub struct Measuring(());

impl Measuring {
    pub fn start() -> Self {
        MEASURING.fetch_add(1, Ordering::Relaxed);
        Self(())
    }

    pub fn is_on() -> bool {
        MEASURING.load(Ordering::Relaxed) > 0
    }
}

impl Drop for Measuring {
    fn drop(&mut self) {
        MEASURING.fetch_sub(1, Ordering::Relaxed);
    }
}

/// Tests run side by side, and one of them must see that nothing is measured.
#[cfg(test)]
pub(crate) mod in_tests {
    use std::sync::{PoisonError, RwLock, RwLockReadGuard, RwLockWriteGuard};

    use super::Measuring;

    static TURNS: RwLock<()> = RwLock::new(());

    pub fn measure() -> (Measuring, RwLockReadGuard<'static, ()>) {
        let turn = TURNS.read().unwrap_or_else(PoisonError::into_inner);
        (Measuring::start(), turn)
    }
    pub fn measure_nothing() -> RwLockWriteGuard<'static, ()> {
        TURNS.write().unwrap_or_else(PoisonError::into_inner)
    }
}
