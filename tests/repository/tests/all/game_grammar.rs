//! The samples import from `plana_world` only what the small game of the grammar uses, which a change must keep working.

use std::collections::BTreeSet;

use crate::files;

const GRAMMAR: &str = "engine/gameplay/tests/all/game_grammar/game.rs";
const MODULE: &str = "plana_world::";

/// The paths of a `use` tree such as `world::{Commands, params::{Res, Sender}}`, and the text behind it.
fn read_tree<'a>(before: &str, text: &'a str, names: &mut BTreeSet<String>) -> &'a str {
    let end = text.find(|next: char| !(next.is_alphanumeric() || "_:*".contains(next)));
    let (path, mut rest) = text.split_at(end.unwrap_or(text.len()));
    let path = format!("{before}{path}");
    if !rest.starts_with('{') {
        names.insert(name_in(&path));
        return rest;
    }
    while !rest.starts_with('}') {
        rest = rest[1..].trim_start();
        if !rest.starts_with('}') {
            rest = read_tree(&path, rest, names);
            // `as` gives it another name.
            rest = &rest[rest.find([',', '}']).expect("a closed `use` tree")..];
        }
    }
    &rest[1..]
}

/// The path up to the type: `world::World` of `world::World::new`.
fn name_in(path: &str) -> String {
    let parts: Vec<&str> = path.split("::").collect();
    let is_type = |part: &&str| part.starts_with(|first: char| first.is_ascii_uppercase());
    let end = parts.iter().position(is_type);
    parts[..end.map_or(parts.len(), |end| end + 1)].join("::")
}

/// What a source file names of `plana_world`, in `use` lines and elsewhere.
fn read_names(source: &str) -> BTreeSet<String> {
    let code = source
        .lines()
        .filter(|line| !line.trim_start().starts_with("//"));
    let code = code.collect::<Vec<_>>().join("\n");
    let mut names = BTreeSet::new();
    for (place, _) in code.match_indices(MODULE) {
        read_tree("", &code[place + MODULE.len()..], &mut names);
    }
    names
}

#[test]
fn games_use_the_world_only_by_its_grammar() {
    let grammar = read_names(&files::read(GRAMMAR));
    let mut problems = Vec::new();
    for game in files::folders_in("samples") {
        for path in files::list(&format!("samples/{game}/src"), &[".rs"]) {
            let names = read_names(&files::read(&path));
            let unknown = names.difference(&grammar);
            problems.extend(unknown.map(|name| format!("{path}: {MODULE}{name}")));
        }
    }
    files::assert_no_problems(
        &format!(
            "A game uses something of `plana_world` that {GRAMMAR} does not. Use one of the names there; if none does \
             the job, add it to the small game there and say why in the pull request, as every game may then rely on it:"
        ),
        &problems,
    );
}

#[test]
fn every_form_of_a_use_line_is_read() {
    let source = "
        // use plana_world::world::World;
        use plana_core::math::Vec3;
        use plana_world::{Component, Reflect as Fields};
        pub use plana_world::world::{
            Commands,
            params::{Res, Sender},
        };
        use plana_world::components;
        use plana_world::system::SystemStage::Input;
        fn look() { plana_world::world::World::new(1); }
    ";
    let names = [
        "Component",
        "Reflect",
        "components",
        "system::SystemStage",
        "world::Commands",
        "world::World",
        "world::params::Res",
        "world::params::Sender",
    ];
    assert_eq!(read_names(source), names.map(str::to_owned).into());
}
