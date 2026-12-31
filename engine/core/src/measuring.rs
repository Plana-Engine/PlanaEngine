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
