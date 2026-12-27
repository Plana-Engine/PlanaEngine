/// Who runs a command.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum EditSource {
    Person,
    /// By the name of its session.
    Agent(String),
}

impl EditSource {
    pub fn agent(session: impl Into<String>) -> Self {
        Self::Agent(session.into())
    }
    pub fn is_agent(&self) -> bool {
        matches!(self, Self::Agent(_))
    }
}
