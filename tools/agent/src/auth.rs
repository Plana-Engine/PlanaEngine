//! The token that shows a client was started by the same person as the engine.

use std::ffi::OsString;
use std::path::{Path, PathBuf};

use log::warn;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::{FileReaders, read_file, write_file_atomic_for};

pub const TOKEN_FOLDER_VARIABLE: &str = "PLANA_AGENT_TOKEN_DIR";

/// Where the engines of this person announce themselves: one token file per port, and the tool catalog.
pub fn default_token_folder() -> PathBuf {
    let variable = |name| std::env::var_os(name).filter(|value: &OsString| !value.is_empty());
    if let Some(folder) = variable(TOKEN_FOLDER_VARIABLE) {
        return folder.into();
    }
    let of_person = if cfg!(windows) {
        variable("LOCALAPPDATA").map(|data| Path::new(&data).join("PlanaEngine/agent"))
    } else {
        variable("XDG_RUNTIME_DIR")
            .map(|run| Path::new(&run).join("plana/agent"))
            .or_else(|| {
                variable("HOME").map(|home| Path::new(&home).join(".local/state/plana/agent"))
            })
    };
    of_person.unwrap_or_else(|| std::env::temp_dir().join("plana_agent"))
}

pub fn token_file(folder: &Path, port: u16) -> PathBuf {
    folder.join(format!("{port}.token"))
}

/// What the engine tells of itself to a client that comes while it does not run.
pub fn tool_catalog_file(folder: &Path) -> PathBuf {
    folder.join("mcp_catalog.json")
}

pub(crate) fn new_token() -> Result<String> {
    let mut bytes = [0u8; 32];
    getrandom::fill(&mut bytes).map_err(|error| {
        Error::new(
            ErrorCode::Internal,
            format!("the system gives no random numbers for the agent token: {error}"),
        )
    })?;
    let mut token = String::new();
    for byte in bytes {
        token += &format!("{byte:02x}");
    }
    Ok(token)
}

/// Takes as long for a nearly right token as for a wrong one.
pub(crate) fn is_token(expected: &str, given: &str) -> bool {
    let difference = expected
        .bytes()
        .zip(given.bytes())
        .fold(0, |difference, (a, b)| difference | (a ^ b));
    !expected.is_empty() && expected.len() == given.len() && difference == 0
}

pub(crate) fn write_token(file: &Path, token: &str) -> Result<()> {
    write_file_atomic_for(file, token.as_bytes(), FileReaders::Owner)
}

pub fn read_token(file: &Path) -> Option<String> {
    match read_file(file) {
        Ok(bytes) => Some(String::from_utf8_lossy(&bytes).trim().to_owned()),
        Err(error) => {
            if error.code != ErrorCode::NotFound {
                warn!("The agent token: {error}");
            }
            None
        }
    }
}

/// Leaves the file of a newer engine that took the port over.
pub(crate) fn remove_token(file: &Path, token: &str) {
    if read_token(file).as_deref() != Some(token) {
        return;
    }
    if let Err(error) = std::fs::remove_file(file) {
        warn!(
            "Could not remove the agent token file '{}': {error}",
            file.display()
        );
    }
}
