# AGENTS.md — PlanaEngine AI Agent Guide

Rust game engine (own ECS, Rapier, wgpu, Slang shaders) for PBR and Toon visuals; only AI agents edit its code.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names.

## 0. This Branch Is Moving From C++ to Rust

All new code is Rust.
The C++ that is still here is only the original to port from: never extend it, and take no style, name rule or tool from it.

- **Where**: The crate `plana_<module>` lies beside the C++ of its module, in `engine/<module>/Cargo.toml` and `src/*.rs`.
  A `.cpp` or `.h` left in a module, or in `tests/<module>/`, means that this part is not finished.
  To read the C++ of a finished one: `git show origin/main:engine/core/include/plana/core/Math.h`.
- **When a module passes**, one commit deletes its C++ with its C++ tests and rewrites its section of ARCHITECTURE for Rust.
- **How**: Take the best shape for Rust, not the C++ line by line.
  Game rules, files and pictures stay the same; a difference that is meant is named in the commit message.
  No new features, and no new names in files, options or messages.
  Our own code or a crate: `own-or-crate`.
- **Style**: The Rust standard: rustfmt without settings, the names of the Rust API Guidelines, clippy.
  Our own rules below add only what these leave open, such as units in names.
  JSON keys stay PascalCase, so that both versions read the same files.
- **Tests**: Every C++ test comes along with its module, in `tests/all/`.
  A test that Rust makes pointless is dropped and a changed condition is named, both with the reason in the commit message.
- **Findings**: A bug, odd behavior, needed improvement or hard-to-read place that you find while porting goes in [the shared document](https://claude.ai/artifact/JPdffcpUKCSPMhHkv7FPHL), in Korean: where, what, whether C++ main has it too, and its state.
  Fix at once what is obvious and quick to fix; it still gets its line there.
- **Compare with C++**: [tools/compare](tools/compare/README.md) gives both engines the same input and reports every difference.
- **Left out on purpose**: Cloth physics.
  Coats and skirts move by spring bones, so their pictures differ from C++; whether cloth comes back is decided after the move, starting from the folder `trials/rapier` of commit 011e505d.
- **Fixes on main**: main stays C++ until everything here passes.
  After a merge of main, a conflict in a deleted file is a fix that still has to be ported.
- **Side by side**: Work on `claude/rust-engine-<topic>`; when its CI is green, merge `claude/rust-engine` into it and push the result to `claude/rust-engine`, often.
  Shared files (`Cargo.toml`, `engine/core`, `engine/world`) take only the small changes that a module needs.

## 1. Principles (decide by these when unclear)

- **No Path to a Mistake** (`no-path-to-mistake`): One way per job; remove a second way instead of documenting which to avoid.
  Fix causes in the structure, with no exception for one function, scene or test; if that seems impossible, explain why and get the user's OK first.
  The engine optimizes by itself: never an optimization that a person or agent picks or switches on, nor a second, faster way beside the normal one (graphics quality chosen by the player is fine).
  It saves only on what is seen; it never changes a game result such as movement, collision or damage.
- **Force the Correct Implementation** (`force-correct`): Structure where wrong code cannot be written > compile error > check or test > a line in the docs.
- **Clear to a New Agent** (`clear-to-new-agent`): Follow the existing pattern over a new one; names say what a thing is.
- **Guards Cost Too** (`guards-cost`): Guard only against mistakes that happened or are likely, and drop a guard once the structure prevents its mistake.

## 2. Commands

```bash
scripts/check/format.sh            # formats all files, Rust too; --check only looks
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
PLANA_RENEW_PICTURES=1 cargo test --workspace   # overwrites the reviewed pictures that no longer fit: look at each
cargo build   # all that is needed to play: target/debug/plana --game <name>
```

Always write `--workspace`: without it cargo takes only the programs and the games.

## 3. Rules Only Review Catches

Hold every change against these; cite rules by slug.

- **Module DAG**: A crate depends only on what the table in ARCHITECTURE 2.1 lists for it; `tests/repository` compares the two, so a new dependency is a decision made there.
  Make a new crate only to cut a dependency or when the code is big enough to need one; else it is a folder in an existing crate.
- **Own Code or a Crate** (`own-or-crate`): What is dangerous when wrong and hard to verify (crypto, physics, unpacking) is a crate; else what decides the look, the feel or how an agent makes a game is ours.
  The rest is a crate if one does all we need equally well or better, leaves us less code, has a commercial-friendly license and brings little size, tools and dependencies for its gain; if none does, a small own one.
  Call a crate from one module only (not the workspace's shared ones, such as `log` and `rayon`), so that it can be replaced when its upkeep ends; the commit that adds one with a single maintainer names the replacement.
- **Docs** (`single-source-of-truth`): Update ARCHITECTURE (boundaries, reasons) and ROADMAP in the change that alters them.
  Rule details go in check messages; dropping a rule means fixing every citation of its slug.
  `docs/research/` never decides anything.
- **One Command for People and Agents** (`shared-editor-commands`): Every engine command is one `EditorCommand` that both Editor and MCP call (ARCHITECTURE 3.7).
- **No Singletons** (`no-singletons`): Objects are instance-owned and injected; only process infrastructure (logging, crash handler) is global.
- **Engine/Game Split** (`tuning-not-constants`): No gameplay, physics or balance numbers in code (`tuning-single-source`); `engine/*` stays genre-agnostic.
  An engine feature's pull request names the later ROADMAP Stage that reuses it; if none, it belongs in the game.
- **State Placement** (`ecs-state-placement`, why: ARCHITECTURE 3.3): State read on a later tick lives in components (large: runtime components), game-wide state in a `GameResource`, never in a `static` or a captured variable.
  A `Service` holds only SDK handles and caches whose loss changes no result.
  Outputs for other modules go in the owner's `*Runtime` component.
  Link entities with `EntityRef`, never an `EntityId` or a name.
- **Axes** (`axis-convention`): Right-handed, `+Y` up, meters; everything, cameras and lights too, faces local `-Z` with `+X` right.
  Vectors, matrices and quaternions are those of `glam`, taken from `plana_core::math`: write `Vec3::NEG_Z`, `X`, `Y` and its yaw helpers, not literals.
  A rotation from a file or a request, or one that can cancel out, goes through `normalize_or_identity` (every other takes `normalize`), a direction that can be through `safe_normalize`, one from a matrix through `extract_rotation` (`Quat::from_mat3` is wrong for a stretched one).
  JSON rotations are degrees `[pitch, yaw, roll]`, +pitch looks up, +yaw turns left.
- **Names** (`names`):
  - Type suffixes: `Config` given when a system or data is created, then never changed; `Params` tuning, Editor command arguments, values code computes and passes on, or `Gpu*Params`; `Settings` player choices, one render effect's values (saved or per frame), or this frame's debug drawing; `Description` what one resource or asset is made from, or a binary record; `Options` one call or CLI; `State` mutable runtime; `Info` query result; `Request` and `Message` what the traits of those names are for; `Item` array element or `UiList` row.
  - Undo reverts an edit (`UndoStack`), Rewind rolls back simulation, Replay plays recorded input; never a bare `Command` (`EditorCommand`, or `Commands` for ECS structural edits).
- **Typed Names and Paths** (`string-ids`): Compared names are `StringId`, stored content paths the types in `asset_path`, closed sets enums; `String` is for the rest.
- **Errors** (`no-panic-on-data`): Functions that can fail return `plana_core::error::Result` with `bail!` and `.context()`; bad files and input never panic.
  A panic is for a mistake in our own code.
  No `.ok()`, `unwrap_or_default()` or `let _ =` on a failure that nobody hears of; where the default is meant, a comment says who reports it.
- **Say it in the type** (`say-it-in-the-type`):
  - A function returns what it reads; it does not fill a `&mut` target.
  - "None" is `Option`, never a nil `Uuid`, an unset `EntityRef`, an empty text or path, `0`, `u32::MAX` or `-1`; convert where a file is read or written.
  - A value that counts only when a `bool` is set, or only for some kinds, goes into an `Option` or an enum with data.
  - No `bool` parameter that a caller cannot read; use an enum or two functions.
  - Values that belong together are one list of structs, not lists side by side; a group of fixed size is an array.
  - A type that saved files hold may change too: an upgrade step converts the old files (`save_game/upgrade.rs`).
- **Unsafe** (`unsafe-in-one-place`): Denied for the whole workspace.
  Where it cannot be avoided, one small file allows it and says for each use why it is sound.
- **Comments** say only what the code cannot, and never compare with the C++ code.
- **Local-Only Content** (`local-only-content`): Non-redistributable assets and their derivatives stay in gitignored paths (`content/local/`, `downloads/`, `scratch/`, ...), licenses beside them: never commit, upload or reference them; tests that need them `SKIP`.
- **Workflow** (`workflow`):
  - Pull requests to `main` wait until the move is done; after that they target it, ready for review (draft only when unfinished or waiting on another).
    Regression fixes say `Fixes-regression-from: #N`; pure reformatting commits go in `.git-blame-ignore-revs`.
  - A pull request that touches what decides a pass (`.github/`, `.claude/`, `Cargo.toml` lints, ruff settings, `scripts/ci/`, `scripts/check/`, `[guardrails]` tests) says which check now lets more through, or that none does.
  - Worktrees go in `../PlanaEngine.worktrees/<name>/`, outputs in `scratch/`, builds in `target/`; delete leftovers, never gitignore them.
    Run git from the repository root, not `git -C`.
  - Keep `.claude`, `.codex` and `.gemini` session-start hooks identical.
  - Say what is measured and what is a guess; compare runs only with identical build, scene and content.

## 4. What a Module Finds Ready

- Data: `#[derive(Reflect)]` for what is saved, edited or inspected, `#[derive(NamedEnum)]` for closed sets (`#[named_enum(snake_case)]` for those that commands take), `#[derive(Component)]` for components.
  JSON keys follow from the field names: `half_extents_m` is `HalfExtentsM` (`json-keys-from-names`).
  Default values are left out; renames go in `scripts/content/migrate_scenes.py`.
- Systems (`scheduled-systems`): All per-tick logic is a function added to the `Scheduler`; its parameters say what it reads and writes.
  Follow [the doors example](games/horror_sample/src/doors.rs): `Query<(&A, &mut B), With<C>>`, `Res`, `Messages`, `Sender`, and `#[derive(SystemParam)]` to bundle them.
- Log lines: `log::info!`, `warn!`, `error!`; the crate's name is the category.
  `plana_core::logging::capture` gives a test the lines.
- Threads: `rayon`.

## 5. Rules for Every Module

- `multiplayer-ready`: Simulation changes only in fixed-tick systems, with time, randomness (`TickRandom`), physics and input from the system's parameters; `Uuid`, not `EntityId`, outside the process (ARCHITECTURE 3.6).
- `tick-rate-from-time`: Step from `FixedTime`; limits per second, not per tick.
- `write-owner`: Engine-computed state is written only by its owner module, which holds the key (`OpenedBy`); others read it and send requests.
- `world-position-float64`: World positions are `WorldPosition`; only a difference from a nearby origin becomes `f32`.
- `headless-builds`: Everything builds and runs without a window and without a GPU.
- `tuning-single-source`: Shared values are a tuning (defaults in code, changes in `tuning/<name>.json`); per-kind values are component fields in prefabs; no profiles.
- `source-conventions`: Foreign axis and unit conversion only in the cooker's `axes.rs`.
- `game-projects`: Games live in `games/<name>/` with no engine edits; content paths start with `engine://` or `game://`.
- `tests-with-every-change`: Tests in the crate's `tests/all/`, one test program per crate.
