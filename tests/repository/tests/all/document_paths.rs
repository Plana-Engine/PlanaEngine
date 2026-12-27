use crate::files;

const PATH_STARTS: [&str; 8] = [
    "engine/", "tools/", "scripts/", "content/", "tests/", "docs/", "games/", ".github/",
];
/// Made by a person or by the cooker.
const MADE_LATER: [&str; 2] = ["content/local", "content/cooked"];
const NOT_PATHS: [&str; 5] = [
    "tests/all",       // in each crate
    "tests/pictures",  // in crates that draw
    "tools/list",      // a method of MCP
    "games/mini_city", // planned in the ROADMAP
    "content/ui",      // planned in the study of the runtime UI
];

fn belongs_to_a_path(letter: char) -> bool {
    letter.is_ascii_alphanumeric() || "_./-".contains(letter)
}

/// The repository paths that a line names. A path with a placeholder ends at the folder that holds it, and
/// "origin/main:engine/..." is a file of another commit.
fn named_paths(line: &str) -> Vec<String> {
    let mut found = Vec::new();
    let mut rest = line;
    while let Some(start) = rest.find(belongs_to_a_path) {
        let word = &rest[start..];
        let end = word
            .find(|letter| !belongs_to_a_path(letter))
            .unwrap_or(word.len());
        let (word, after) = word.split_at(end);
        rest = after;
        let is_of_another_commit = line[..line.len() - rest.len() - word.len()].ends_with(':');
        if is_of_another_commit || !PATH_STARTS.iter().any(|folder| word.starts_with(folder)) {
            continue;
        }
        let path = if after.starts_with(['*', '<', '{']) {
            word.rsplit_once('/').map_or("", |(folder, _)| folder)
        } else {
            word.trim_end_matches(['.', '/', '-'])
        };
        found.push(path.to_owned());
    }
    found
}

fn may_be_missing(path: &str) -> bool {
    let is_made_later = MADE_LATER.iter().any(|folder| {
        path.strip_prefix(folder)
            .is_some_and(|rest| rest.is_empty() || rest.starts_with('/'))
    });
    is_made_later || NOT_PATHS.contains(&path)
}

#[test]
fn a_path_ends_at_its_placeholder() {
    let line = "see `engine/ui/src/lib.rs`. games/<name>/content/*.json, tests/scripts/a_*.png, my/engine/x, main:engine/y";
    assert_eq!(
        named_paths(line),
        ["engine/ui/src/lib.rs", "games", "tests/scripts"]
    );
}

/// A study in docs/research describes the engine of its day.
#[test]
fn documents_name_only_files_that_exist() {
    let documents = ["AGENTS.md".to_owned(), "README.md".to_owned()]
        .into_iter()
        .chain(files::list("docs", &[".md"]))
        .filter(|path| !path.starts_with("docs/research/"))
        .chain(files::list("games", &[".md"]));
    let mut problems = Vec::new();
    for document in documents {
        let folder = document.rsplit_once('/').map_or("", |(folder, _)| folder);
        for line in files::read(&document).lines() {
            let missing = named_paths(line)
                .into_iter()
                .filter(|path| !may_be_missing(path))
                .filter(|path| !files::exists(path) && !files::exists(&format!("{folder}/{path}")));
            problems.extend(missing.map(|path| format!("{document}: {path}")));
        }
    }
    problems.sort();
    problems.dedup();
    files::assert_no_problems(
        "These documents name files that do not exist. Name the file of today, or leave the path out:",
        &problems,
    );
}
