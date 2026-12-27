# Moving the engine to Rust

This branch turns the C++ engine into Rust, module by module. main stays C++ until everything here passes. This file goes away with the last C++ module.

## Where things are

- The Rust crate of a module lies beside its C++: `engine/<module>/Cargo.toml` and `src/*.rs`, named `plana_<module>`. Crates depend on each other as `cmake/ModuleDependencies.cmake` says.
- The C++ of a module, its tests in `tests/<module>` included, is deleted in the commit in which its Rust version passes. When main is merged later, a conflict in a deleted file is a fix that still has to be ported.
- `trials/<name>` holds an experiment as a workspace of its own. Nothing in the engine uses it.

## Rules

- Take the best shape for Rust, not the C++ line by line. Game rules, files and pictures stay the same; a difference that is meant is named in the commit message.
- No new features, and no new names in files, options or messages.
- Every C++ test comes along with its module, with the same conditions, in `tests/all/`.
- Use a crate where it gives equal results, before porting a helper.
- `unsafe` is denied for the whole workspace. Where it cannot be avoided, one small file allows it and says for each use why it is sound.
- A comment says only what the code cannot.

## What a module finds ready

- `plana_core::error`: `Result`, `Error`, `bail!`, `.context()`. Libraries return errors; they never panic on bad files or input.
- `log::info!`, `warn!`, `error!`: the category is the crate's name. `plana_core::logging::capture` gives a test the lines.
- `#[derive(Reflect)]` for data that is saved, edited or inspected, `#[derive(NamedEnum)]` for enums. The JSON name of `half_extents_m` is `HalfExtentsM`.
- `#[derive(Component)]`, and systems as functions: see `engine/world/examples/doors/doors.rs`.
- `rayon` for work on all threads.

## Before a push

```
cargo fmt --all --check
cargo clippy --workspace --exclude plana_cooker --all-targets -- -D warnings
cargo test --workspace --exclude plana_cooker
```

Work on `claude/rust-engine-<topic>`. When its CI is green, merge `claude/rust-engine` into it, then push the result to `claude/rust-engine`. Push whole, working parts, often. Shared files (`Cargo.toml`, `engine/core`, `engine/world`) take only small changes that a module needs.
