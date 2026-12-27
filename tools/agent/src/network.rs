use std::thread::JoinHandle;

use plana_core::error::{Error, ErrorCode, Result};
use tokio_util::sync::CancellationToken;

/// The thread that talks to the clients; the engine's own thread only runs what they ask.
pub(crate) struct Network {
    stopping: CancellationToken,
    thread: Option<JoinHandle<()>>,
}

impl Network {
    /// `serving` ends soon after `stopping` is cancelled.
    pub fn start(
        stopping: CancellationToken,
        serving: impl Future<Output = ()> + Send + 'static,
    ) -> Result<Self> {
        let failed = |error: std::io::Error| {
            Error::new(
                ErrorCode::Internal,
                format!("the thread for the agents did not start: {error}"),
            )
        };
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()
            .map_err(failed)?;
        let thread = std::thread::Builder::new()
            .name("agents".to_owned())
            .spawn(move || {
                runtime.block_on(serving);
                // A read of stdin cannot be interrupted, so nobody waits for it.
                runtime.shutdown_background();
            })
            .map_err(failed)?;
        Ok(Self {
            stopping,
            thread: Some(thread),
        })
    }
}

impl Drop for Network {
    fn drop(&mut self) {
        self.stopping.cancel();
        if let Some(thread) = self.thread.take() {
            // A panic there was already reported.
            _ = thread.join();
        }
    }
}
