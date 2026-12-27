//! Which build of which commit this program is.

use crate::disk::read_file;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BuildInfo {
    pub commit: String,
    /// Whether the checkout held changes that were not committed.
    pub dirty: bool,
    pub config: &'static str,
}

impl BuildInfo {
    /// Of the build that last finished this executable or the game code it loads: whoever builds writes
    /// `<executable>.built` with the start of the build in seconds, the commit, and `changed` or `unchanged`.
    pub fn read() -> Self {
        let mut record = std::env::current_exe().unwrap_or_default().into_os_string();
        record.push(".built");
        let text = read_file(record.as_ref()).unwrap_or_default();
        Self::parse(&String::from_utf8_lossy(&text))
    }

    pub fn parse(record: &str) -> Self {
        let words: Vec<_> = record.split_whitespace().collect();
        let (commit, dirty) = match words[..] {
            [_, commit, checkout, ..] => (commit, checkout == "changed"),
            _ => ("unknown", false),
        };
        Self {
            commit: commit.to_owned(),
            dirty,
            config: if cfg!(debug_assertions) {
                "Debug"
            } else {
                "Release"
            },
        }
    }
}
