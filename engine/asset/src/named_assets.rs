//! Finds the names of assets in text, such as the code of a game.

use memchr::memmem;

/// Only the Editor has these; no package holds them.
pub const EDITOR_CONTENT_PREFIX: &str = "engine://editor/";
/// The folders of a game that hold no code that it runs.
pub const FOLDERS_WITHOUT_GAME_CODE: [&str; 3] = ["content", "tests", "target"];

pub struct AssetName<'a> {
    pub name: String,
    /// The text in front of the name.
    pub before: &'a [u8],
    /// The text behind the name.
    pub after: &'a [u8],
}

pub fn is_code(path: &str) -> bool {
    path.ends_with(".rs")
}

fn is_name_character(letter: u8) -> bool {
    letter.is_ascii_alphanumeric() || b"_-./".contains(&letter)
}

/// The names in the text that begin with the root ("engine://" or "game://").
pub fn find_asset_names<'a>(text: &'a [u8], root: &str) -> Vec<AssetName<'a>> {
    memmem::find_iter(text, root)
        .map(|start| {
            let rest = &text[start + root.len()..];
            let is_behind = |&letter: &u8| !is_name_character(letter);
            let length = rest.iter().position(is_behind).unwrap_or(rest.len());
            let (tail, after) = rest.split_at(length);
            AssetName {
                name: format!("{root}{}", String::from_utf8_lossy(tail)),
                before: &text[..start],
                after,
            }
        })
        .collect()
}

/// The names that start a string: what comments and messages mention does not count.
pub fn find_quoted_names<'a>(text: &'a [u8], root: &str) -> Vec<AssetName<'a>> {
    let mut names = find_asset_names(text, root);
    names.retain(|found| found.before.ends_with(b"\""));
    names
}

impl AssetName<'_> {
    /// The string holds nothing behind the name that starts it.
    pub fn is_whole_string(&self) -> bool {
        self.after.starts_with(b"\"")
    }

    /// Whether a name in code is written straight into a path type, as in `MeshPath::new("engine://...")`: in a plain
    /// string, code could still put more text behind it.
    pub fn is_in_path_type(&self) -> bool {
        let before = self.before.strip_suffix(b"\"").unwrap_or(self.before);
        before.trim_ascii_end().ends_with(b"Path::new(")
    }
}
