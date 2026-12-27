//! Which Git repository and branch a folder is in, read from the files of Git.

use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GitCheckout {
    pub repository: String,
    /// Or the start of the commit's hash while no branch is checked out.
    pub branch: String,
}

fn read_trimmed(file: &Path) -> Option<String> {
    let text = fs::read_to_string(file).ok()?;
    Some(text.trim().to_owned()).filter(|text| !text.is_empty())
}

/// The .git of a worktree and of a submodule is a file that names the real folder ("gitdir: <path>").
fn find_git_folder(folder: &Path) -> Option<PathBuf> {
    std::path::absolute(folder)
        .ok()?
        .ancestors()
        .find_map(|folder| {
            let git = folder.join(".git");
            if git.is_dir() {
                return Some(git);
            }
            let named = read_trimmed(&git)?;
            Some(folder.join(named.strip_prefix("gitdir:")?.trim()))
        })
}

fn read_origin_address(config: &Path) -> Option<String> {
    let text = read_trimmed(config)?;
    let mut lines = text.lines().map(str::trim);
    lines.find(|line| *line == r#"[remote "origin"]"#)?;
    lines
        .take_while(|line| !line.starts_with('['))
        .filter_map(|line| line.split_once('='))
        .find(|(key, _)| key.trim() == "url")
        .map(|(_, address)| address.trim().to_owned())
}

/// <https://host/owner/name.git> and git@host:name.git are both "name".
fn repository_name(address: &str) -> Option<&str> {
    let address = address.trim_end_matches('/');
    let name = address.rsplit(['/', '\\', ':']).next()?;
    Some(name.strip_suffix(".git").unwrap_or(name)).filter(|name| !name.is_empty())
}

pub fn read_git_checkout(folder: &Path) -> Option<GitCheckout> {
    const SHORT_HASH_LENGTH: usize = 7;
    let git = find_git_folder(folder)?;
    let head = read_trimmed(&git.join("HEAD"))?;
    // A worktree has a HEAD of its own and shares the rest with the folder that commondir names.
    let shared = read_trimmed(&git.join("commondir"));
    let common = shared.map_or_else(
        || Some(git.clone()),
        |shared| git.join(shared).canonicalize().ok(),
    )?;
    let address = read_origin_address(&common.join("config"));
    let folder_name = || common.parent()?.file_name()?.to_str();
    let repository = address
        .as_deref()
        .and_then(repository_name)
        .or_else(folder_name);
    let branch = match head.strip_prefix("ref: refs/heads/") {
        Some(branch) => branch.to_owned(),
        None => head.chars().take(SHORT_HASH_LENGTH).collect(),
    };
    Some(GitCheckout {
        repository: repository.unwrap_or_default().to_owned(),
        branch,
    })
}
