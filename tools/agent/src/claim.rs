use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};

/// Lets one agent have an engine for itself, so that two do not drive the same game.
#[derive(Clone, Debug, Default)]
pub struct EngineClaim {
    held: Arc<AtomicBool>,
}

impl EngineClaim {
    /// `None` while another agent holds the engine.
    pub fn take(&self) -> Option<HeldEngine> {
        let was_held = self.held.swap(true, Ordering::AcqRel);
        (!was_held).then(|| HeldEngine {
            held: self.held.clone(),
        })
    }
}

/// The engine is free again when it is dropped.
#[derive(Debug)]
pub struct HeldEngine {
    held: Arc<AtomicBool>,
}

impl Drop for HeldEngine {
    fn drop(&mut self) {
        self.held.store(false, Ordering::Release);
    }
}
