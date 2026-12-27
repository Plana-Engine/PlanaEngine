//! The dependencies between our crates are those that ARCHITECTURE 2 shows, so that a new one is a decision.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::json::Json;

/// They test the others, or are no module.
const NOT_IN_THE_TABLE: [&str; 3] = ["plana_compare", "plana_derive", "plana_playtest"];

type Dependencies = BTreeMap<String, BTreeSet<String>>;

fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn read_architecture() -> String {
    std::fs::read_to_string(repository().join("docs/ARCHITECTURE.md")).unwrap()
}

/// What each of our crates links, by the names of the crates.
fn read_crates() -> Dependencies {
    let mut command = Command::new(env!("CARGO"));
    command.args([
        "metadata",
        "--no-deps",
        "--offline",
        "--format-version",
        "1",
    ]);
    let output = command.current_dir(repository()).output().unwrap();
    assert!(output.status.success(), "{output:?}");
    let metadata = Json::parse(&output.stdout).unwrap();
    let name_of = |json: &Json| json.str_or("name", "").to_owned();
    let links = |package: &Json| {
        let all = package.get("dependencies").elements().iter();
        let ours = all.filter(|found| found.get("path").as_str().is_some());
        let linked = ours.filter(|found| found.get("kind").as_str().is_none());
        let names = linked.map(name_of);
        names.filter(|name| name != "plana_derive").collect()
    };
    let packages = metadata.get("packages").elements().iter();
    packages
        .map(|package| (name_of(package), links(package)))
        .collect()
}

fn is_module(name: &str) -> bool {
    name.starts_with("plana") && !NOT_IN_THE_TABLE.contains(&name)
}

/// The rows "| `plana_ai` | what it holds | `core`, `world` |".
fn read_table() -> Dependencies {
    let text = read_architecture();
    let rows = text.lines().filter_map(|line| {
        let cells: Vec<&str> = line.split('|').map(str::trim).collect();
        let [_, name, _, dependencies, _] = cells[..] else {
            return None;
        };
        let name = name.strip_prefix('`')?.strip_suffix('`')?;
        is_module(name).then(|| {
            let names = dependencies.split('`').skip(1).step_by(2);
            let names = names.map(|name| format!("plana_{name}"));
            (name.to_owned(), names.collect())
        })
    });
    rows.collect()
}

/// The arrows `A & B --> C & D` between the boxes `A["ai"]`.
fn read_diagram() -> Dependencies {
    let text = read_architecture();
    let start = text.find("flowchart TD").unwrap();
    let diagram = &text[start..start + text[start..].find("```").unwrap()];
    let boxes: BTreeMap<&str, String> = diagram
        .lines()
        .filter_map(|line| {
            let (id, label) = line.trim().split_once("[\"")?;
            let label = label.strip_suffix("\"]")?;
            let is_program = label == "plana" || label.starts_with("games/");
            let name = if is_program {
                label.to_owned()
            } else {
                format!("plana_{label}")
            };
            Some((id, name))
        })
        .collect();
    let mut arrows = Dependencies::new();
    for line in diagram.lines() {
        let ends: Vec<Vec<&str>> = line
            .split("-->")
            .map(|ids| ids.split('&').map(str::trim).collect())
            .collect();
        for pair in ends.windows(2) {
            for from in &pair[0] {
                let to = pair[1].iter().map(|id| boxes[id].clone());
                arrows.entry(boxes[from].clone()).or_default().extend(to);
            }
        }
    }
    arrows
}

fn reachable(arrows: &Dependencies, from: &str) -> BTreeSet<String> {
    let mut found = BTreeSet::new();
    let mut open = vec![from.to_owned()];
    while let Some(name) = open.pop() {
        for next in arrows.get(&name).into_iter().flatten() {
            if found.insert(next.clone()) {
                open.push(next.clone());
            }
        }
    }
    found
}

#[test]
fn the_module_table_lists_what_each_crate_links() {
    let table = read_table();
    let mut wrong = Vec::new();
    for (name, links) in read_crates().iter().filter(|(name, _)| is_module(name)) {
        if table.get(name) != Some(links) {
            let names = links.iter().map(|link| link.trim_start_matches("plana_"));
            let cell: Vec<String> = names.map(|name| format!("`{name}`")).collect();
            wrong.push(format!("{name}: {}", cell.join(", ")));
        }
    }
    assert!(
        wrong.is_empty(),
        "docs/ARCHITECTURE.md 2.1 should say, if these dependencies are wanted:\n{}",
        wrong.join("\n")
    );
}

#[test]
fn the_module_diagram_agrees_with_the_table() {
    let (table, arrows) = (read_table(), read_diagram());
    for (name, dependencies) in &table {
        // The diagram leaves out `core`, and the library that bundles others.
        let bundles = ["plana_core", "plana_engine_library"];
        if bundles.contains(&name.as_str()) {
            continue;
        }
        let reachable = reachable(&arrows, name);
        let shown = |other: &&String| !bundles.contains(&other.as_str());
        for dependency in dependencies.iter().filter(shown) {
            let has_path = reachable.contains(dependency);
            assert!(has_path, "no arrows lead from {name} to {dependency}");
        }
        for next in arrows.get(name).into_iter().flatten() {
            let is_listed = dependencies.contains(next);
            assert!(
                is_listed,
                "the arrow from {name} to {next} is no dependency"
            );
        }
    }
}

#[test]
fn a_game_links_only_what_the_engine_library_holds() {
    let crates = read_crates();
    let mut allowed = crates["plana_engine_library"].clone();
    allowed.extend(["plana_engine_library", "plana_launch"].map(str::to_owned));
    let games = crates.iter().filter(|(name, _)| !name.starts_with("plana"));
    for (game, links) in games {
        let others: Vec<_> = links.difference(&allowed).collect();
        assert!(others.is_empty(), "{game} links {others:?}");
    }
}
