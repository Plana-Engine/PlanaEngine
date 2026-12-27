use std::sync::mpsc;

use tokio::sync::oneshot;

use crate::EditorCommands;

pub(crate) type Job = Box<dyn FnOnce(&mut EditorCommands) + Send>;

/// Runs work of another thread on the thread of the engine, between two frames.
#[derive(Clone)]
pub struct EngineHandle {
    jobs: mpsc::Sender<Job>,
}

impl EngineHandle {
    pub(crate) fn new() -> (Self, mpsc::Receiver<Job>) {
        let (jobs, waiting) = mpsc::channel();
        (Self { jobs }, waiting)
    }

    /// `None` when the engine ends first.
    pub async fn run<T: Send + 'static>(
        &self,
        work: impl FnOnce(&mut EditorCommands) -> T + Send + 'static,
    ) -> Option<T> {
        let (answer, answered) = oneshot::channel();
        let job = move |commands: &mut EditorCommands| {
            // Whoever asked may have left.
            _ = answer.send(work(commands));
        };
        self.jobs.send(Box::new(job)).ok()?;
        answered.await.ok()
    }
}
