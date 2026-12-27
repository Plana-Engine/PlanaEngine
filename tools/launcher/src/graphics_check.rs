//! Whether this PC can run the engine.

use std::sync::{Arc, OnceLock};

use crate::desktop::{GraphicsAdapter, find_graphics_adapter};

#[derive(Default)]
pub struct GraphicsCheck {
    unsupported: Arc<OnceLock<GraphicsAdapter>>,
}

impl GraphicsCheck {
    /// Loads the graphics driver, which can take seconds and holds up other loading: only once the page is on screen.
    pub fn start(&self) {
        let unsupported = self.unsupported.clone();
        std::thread::spawn(move || {
            if let Err(error) = plana_rhi::check_graphics() {
                log::warn!("{error}");
                unsupported.get_or_init(find_graphics_adapter);
            }
        });
    }

    /// The card that cannot; `None` also while the answer is not here.
    pub fn unsupported(&self) -> Option<&GraphicsAdapter> {
        self.unsupported.get()
    }
}
