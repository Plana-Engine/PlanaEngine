//! The table and the diagram of ARCHITECTURE section 2 show the crates as they are.

use std::collections::{BTreeMap, BTreeSet};

use crate::files;

const ARCHITECTURE: &str = "docs/ARCHITECTURE.md";
/// `core` holds the derives, and the other two use whatever they test.
const LEFT_OUT: [&str; 3] = ["derive", "compare", "playtest"];
/// The diagram does not show these two.
const NOT_DRAWN: [&str; 2] = ["core", "engine_library"];

/// The modules that each module reaches, by name without `plana_`; the program of the engine is `plana`.
type Dependencies = BTreeMap<String, BTreeSet<String>>;

/// The crates that a crate uses outside its tests.
fn used_crates(folder: &str) -> Vec<String> {
    let manifest = files::read(&format!("{folder}/Cargo.toml"));
    let mut is_dependency = false;
    let mut names = Vec::new();
    for line in manifest.lines() {
        if line.starts_with('[') {
            // Also `[target.'cfg(windows)'.dependencies]`.
            is_dependency = line == "[dependencies]" || line.ends_with(".dependencies]");
        } else if is_dependency && line.starts_with(|first: char| first.is_ascii_alphabetic()) {
            names.push(line.split(['.', ' ', '=']).next().unwrap().to_owned());
        }
    }
    names
}

/// The folders of the crates of the engine and its tools.
fn crate_folders() -> Vec<String> {
    let folders = ["engine", "tools"].into_iter().flat_map(|group| {
        let names = files::folders_in(group);
        names
            .into_iter()
            .filter(|name| !LEFT_OUT.contains(&name.as_str()))
            .map(move |name| format!("{group}/{name}"))
    });
    folders
        .filter(|folder| files::exists(&format!("{folder}/Cargo.toml")))
        .collect()
}

/// The modules that a crate uses.
fn dependencies_of(folder: &str) -> BTreeSet<String> {
    used_crates(folder)
        .iter()
        .filter_map(|name| name.strip_prefix("plana_"))
        .filter(|module| !LEFT_OUT.contains(module))
        .map(str::to_owned)
        .collect()
}

fn read_crates() -> Dependencies {
    let folders = crate_folders().into_iter();
    folders
        .map(|folder| {
            let manifest = files::read(&format!("{folder}/Cargo.toml"));
            let name = manifest
                .lines()
                .find_map(|line| line.strip_prefix("name = \""))
                .unwrap()
                .trim_end_matches('"');
            let module = name.trim_start_matches("plana_").to_owned();
            (module, dependencies_of(&folder))
        })
        .collect()
}

/// The names in backticks of a cell.
fn names_in_cell(cell: &str) -> BTreeSet<String> {
    let names = cell.split('`').skip(1).step_by(2);
    names
        .map(|name| name.trim_start_matches("plana_").to_owned())
        .collect()
}

fn read_table(architecture: &str) -> Dependencies {
    let rows = architecture
        .lines()
        .filter(|line| line.starts_with("| `plana_") || line.starts_with("| `plana`"));
    rows.map(|row| {
        let cells: Vec<&str> = row.split('|').map(str::trim).collect();
        let name = names_in_cell(cells[1]).pop_first().unwrap();
        (name, names_in_cell(cells[3]))
    })
    .collect()
}

/// The arrows of the first Mermaid diagram: `A --> B & C --> D`.
fn read_diagram(architecture: &str) -> Dependencies {
    let diagram = architecture.split("```").nth(1).unwrap();
    let mut names = BTreeMap::new();
    let mut arrows = Dependencies::new();
    for line in diagram.lines().map(str::trim) {
        if let Some((node, name)) = line.split_once("[\"") {
            names.insert(node, name.trim_end_matches("\"]"));
        }
        let ends: Vec<Vec<&str>> = line
            .split("-->")
            .map(|end| end.split('&').map(str::trim).collect())
            .collect();
        for (from, to) in ends.iter().zip(ends.iter().skip(1)) {
            for from in from {
                let to = to.iter().map(|node| names[node].to_owned());
                arrows.entry(names[from].to_owned()).or_default().extend(to);
            }
        }
    }
    for name in names.values() {
        arrows.entry((*name).to_owned()).or_default();
    }
    arrows
}

/// Everything that `module` uses, directly or through others.
fn reached_from(module: &str, dependencies: &Dependencies) -> BTreeSet<String> {
    let mut found = BTreeSet::new();
    let mut open = vec![module];
    while let Some(module) = open.pop() {
        for next in dependencies.get(module).into_iter().flatten() {
            if found.insert(next.clone()) {
                open.push(next);
            }
        }
    }
    found
}

#[test]
fn the_table_lists_what_each_crate_uses() {
    let crates = read_crates();
    let table = read_table(&files::read(ARCHITECTURE));
    let mut problems = Vec::new();
    for (module, uses) in &crates {
        if table.get(module) != Some(uses) {
            let uses: Vec<String> = uses.iter().map(|name| format!("`{name}`")).collect();
            problems.push(format!("| `plana_{module}` | ... | {} |", uses.join(", ")));
        }
    }
    let gone = table.keys().filter(|module| !crates.contains_key(*module));
    problems.extend(gone.map(|module| format!("{module}: no such crate")));
    files::assert_no_problems(
        "The table of ARCHITECTURE 2.1 differs from the Cargo.toml files. If the dependency is meant, the row is:",
        &problems,
    );
}

#[test]
fn the_diagram_reaches_what_each_crate_reaches() {
    let crates = read_crates();
    let diagram = read_diagram(&files::read(ARCHITECTURE));
    let mut problems = Vec::new();
    for module in crates
        .keys()
        .filter(|name| !NOT_DRAWN.contains(&name.as_str()))
    {
        if !diagram.contains_key(module) {
            problems.push(format!("no box for {module}"));
            continue;
        }
        let drawn = reached_from(module, &diagram);
        let mut real = reached_from(module, &crates);
        real.retain(|name| !NOT_DRAWN.contains(&name.as_str()));
        let missing = real
            .difference(&drawn)
            .map(|to| format!("no arrow leads from {module} to {to}"));
        problems.extend(missing);
        let wrong = drawn
            .difference(&real)
            .map(|to| format!("{module} does not use {to}"));
        problems.extend(wrong);
    }
    files::assert_no_problems("The diagram of ARCHITECTURE 2:", &problems);
}

#[test]
fn games_use_only_the_engine_library_and_nothing_uses_a_game() {
    let crates = read_crates();
    let mut allowed = crates["engine_library"].clone();
    allowed.extend(["engine_library", "launch"].map(str::to_owned));
    let games = files::folders_in("games");
    let mut problems = Vec::new();
    for game in &games {
        let folder = format!("games/{game}");
        if files::exists(&format!("{folder}/Cargo.toml")) {
            let forbidden = dependencies_of(&folder);
            let forbidden = forbidden.difference(&allowed);
            problems.extend(forbidden.map(|module| format!("{folder} uses plana_{module}")));
        }
    }
    for folder in crate_folders() {
        let used = used_crates(&folder);
        let used = used.iter().filter(|name| games.contains(name));
        problems.extend(used.map(|game| format!("{folder} uses the game {game}")));
    }
    files::assert_no_problems(
        "A game stands on the engine library, and the engine knows no game (AGENTS.md rule `game-projects`):",
        &problems,
    );
}
