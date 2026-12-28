//! A source file that no `mod` line names is never compiled, and its tests are silently left out.

use crate::files;

/// Whether `source` has the line "mod name;", which may say who sees the module.
fn declares(source: &str, name: &str) -> bool {
    let line_end = format!("mod {name};");
    source.lines().any(|line| {
        let before = line.trim().strip_suffix(&line_end);
        before.is_some_and(|before| before.is_empty() || before.starts_with("pub"))
    })
}

/// The files that can declare the module in `path`, and its name.
fn parents(path: &str) -> (Vec<String>, &str) {
    let module = path.strip_suffix("/mod.rs");
    let module = module.unwrap_or_else(|| path.strip_suffix(".rs").unwrap());
    let (folder, name) = module.rsplit_once('/').unwrap();
    let beside = ["main.rs", "lib.rs", "mod.rs"].map(|file| format!("{folder}/{file}"));
    let above = format!("{folder}.rs");
    (beside.into_iter().chain([above]).collect(), name)
}

/// Cargo starts a program or a library there by itself.
fn is_found_by_cargo(path: &str) -> bool {
    ["/main.rs", "/src/lib.rs"]
        .iter()
        .any(|end| path.ends_with(end))
        || path.contains("/src/bin/")
}

#[test]
fn every_source_file_is_compiled() {
    let mut problems = Vec::new();
    for manifest in ["engine", "tools", "games", "tests"]
        .iter()
        .flat_map(|folder| files::list(folder, &["Cargo.toml"]))
    {
        let targets = files::read(&manifest);
        let package = manifest.strip_suffix("/Cargo.toml").unwrap();
        let sources = ["src", "tests"].map(|part| format!("{package}/{part}"));
        for path in sources
            .iter()
            .flat_map(|folder| files::list(folder, &[".rs"]))
        {
            let in_package = &path[package.len() + 1..];
            if is_found_by_cargo(&path) || targets.contains(&format!("\"{in_package}\"")) {
                continue;
            }
            let (parents, name) = parents(&path);
            let is_declared = parents
                .iter()
                .any(|parent| files::exists(parent) && declares(&files::read(parent), name));
            if !is_declared {
                problems.push(format!("{path}: no `mod {name};` names it"));
            }
        }
    }
    files::assert_no_problems("A file without a `mod` line is never compiled:", &problems);
}

#[test]
fn a_mod_line_counts_only_for_its_own_file() {
    let source = "mod doors;\n    pub(crate) mod keys;\n// mod maps;\nmod inline {}\n";
    let found = ["doors", "keys", "maps", "inline", "oors"].map(|name| declares(source, name));
    assert_eq!(found, [true, true, false, false, false]);
    assert_eq!(parents("a/src/ui/mod.rs").1, "ui");
    assert!(
        parents("a/src/ui/rows.rs")
            .0
            .contains(&"a/src/ui.rs".to_owned())
    );
}

#[test]
fn every_game_is_built() {
    let workspace = files::read("Cargo.toml");
    let games = files::folders_in("games").into_iter();
    let games = games.filter(|game| files::exists(&format!("games/{game}/Cargo.toml")));
    // In `members` and in `default-members`.
    let forgotten = games.filter(|game| {
        let entry = format!("\"games/{game}\",");
        workspace
            .lines()
            .filter(|line| line.trim() == entry)
            .count()
            != 2
    });
    files::assert_no_problems(
        "Cargo.toml names each game in `members` and in `default-members`; else no build or test sees it:",
        &forgotten.collect::<Vec<_>>(),
    );
}
