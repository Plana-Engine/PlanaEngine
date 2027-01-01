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
    for manifest in ["engine", "tools", "samples", "tests"]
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
fn every_sample_is_built() {
    let workspace = files::read("Cargo.toml");
    let games = files::folders_in("samples").into_iter();
    let games = games.filter(|game| files::exists(&format!("samples/{game}/Cargo.toml")));
    let forgotten = games.filter(|game| {
        let entry = format!("\"samples/{game}\",");
        let entries = workspace.lines().filter(|line| line.trim() == entry);
        entries.count() != 2
    });
    files::assert_no_problems(
        "Cargo.toml names each sample in `members` and in `default-members`; else no build or test sees it:",
        &forgotten.collect::<Vec<_>>(),
    );
}

/// Whether a manifest builds no test program for the library or a program in `src/`.
fn leaves_out_unit_tests(manifest: &str) -> bool {
    manifest.split("\n[").any(|section| {
        let is_target = section.starts_with("lib]") || section.starts_with("[bin]]");
        is_target && section.contains("\ntest = false") && !section.contains("tests/")
    })
}

#[test]
fn only_crates_with_unit_tests_build_a_program_for_them() {
    let mut problems = Vec::new();
    for path in ["engine", "tools", "samples"]
        .iter()
        .flat_map(|folder| files::list(folder, &["Cargo.toml"]))
    {
        let sources = path.replace("Cargo.toml", "src");
        let has_tests = files::list(&sources, &[".rs"]).iter().any(|source| {
            let text = files::read(source);
            text.contains("#[test]") || text.contains("#[cfg(test)]")
        });
        match (has_tests, leaves_out_unit_tests(&files::read(&path))) {
            (true, true) => problems.push(format!(
                "{path}: `src/` has tests that never run; remove `test = false`"
            )),
            (false, false) => {
                problems.push(format!("{path}: add `test = false` under `[lib]`"));
            }
            _ => {}
        }
    }
    files::assert_no_problems(
        "Cargo builds each library a second time for the tests in `src/`, so a crate without any says `test = false`:",
        &problems,
    );
}

#[test]
fn a_program_for_tests_alone_leaves_out_no_unit_test() {
    let lib = "[package]\nname = \"a\"\n\n[lib]\ntest = false\n";
    let helper = "[package]\n\n[[bin]]\npath = \"tests/all/helper.rs\"\ntest = false\n";
    assert!(leaves_out_unit_tests(lib));
    assert!(leaves_out_unit_tests(
        "[package]\n\n[[bin]]\nname = \"b\"\ntest = false\n"
    ));
    assert!(!leaves_out_unit_tests(helper));
    assert!(!leaves_out_unit_tests("[package]\n\n[lib]\nname = \"a\"\n"));
}

#[test]
fn engine_jobs_share_the_core_pools() {
    let mut problems = Vec::new();
    for folder in files::folders_in("engine") {
        for path in files::list(&format!("engine/{folder}/src"), &[".rs"]) {
            let source = files::read(&path);
            let infrastructure = matches!(
                path.as_str(),
                "engine/platform/src/process.rs"
                    | "engine/platform/src/crash_calls.rs"
                    | "engine/runtime/src/runtime/graphics/render_thread.rs"
            );
            let workers = path == "engine/core/src/workers.rs";
            let task = path == "engine/core/src/blocking.rs";
            let mut lines = source.lines().enumerate().peekable();
            while let Some((index, line)) = lines.next() {
                let line = line.trim();
                if line == "#[cfg(test)]"
                    && lines
                        .peek()
                        .is_some_and(|(_, next)| next.starts_with("mod tests {"))
                {
                    break;
                }
                if line.starts_with("//") {
                    continue;
                }
                let pool = line.contains("ThreadPoolBuilder") || line.contains("rayon::spawn");
                let thread = ["thread::spawn", "thread::scope", "thread::Builder"]
                    .iter()
                    .any(|call| line.contains(call));
                if (pool && !workers)
                    || (thread && !infrastructure)
                    || (line.contains(".recv()") && !infrastructure && !task && !workers)
                {
                    problems.push(format!("{path}:{}: {line}", index + 1));
                }
            }
        }
    }
    files::assert_no_problems(
        "Use rayon for scoped frame work, background::Prepared for later reads and blocking::Task for driver or file jobs:",
        &problems,
    );
}
