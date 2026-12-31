# AGENTS.md — PlanaEngine AI Agent Guide

**Goal: from one plain sentence such as "make me a roguelike", an AI agent makes a complete, AAA-level, fun game with this engine.**
When unclear, choose what brings that closer; how it is judged: ROADMAP "합격 기준".

Rust game engine (own ECS, Rapier, wgpu, Slang shaders) for PBR and Toon visuals; only AI agents edit its code.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names.

## 1. Principles (decide by these when unclear)

- **No Path to a Mistake** (`no-path-to-mistake`): One way per job; remove a second way instead of documenting which to avoid.
  Fix causes in the structure, with no exception for one function, scene or test; if that seems impossible, explain why and get the user's OK first.
  The engine optimizes by itself: never an optimization that a person or agent picks or switches on, nor a second, faster way beside the normal one (graphics quality chosen by the player is fine).
  It never changes a game result (movement, collision, damage) near a player, and decides by the state of the world alone.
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
For one test too, `cargo test --workspace --test all <name>`: with `-p <crate>` cargo picks other features of the libraries, builds the engine a second time, and `target/debug/plana` may not start until the next `cargo build`.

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
  A `Service` holds only SDK handles and caches whose loss changes no result: no snapshot has it, so state in it is lost by a rewind.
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
- **Say it in the type** (`say-it-in-the-type`):
  - A function returns what it reads; it does not fill a `&mut` target.
  - "None" is `Option`, never an unset `EntityRef`, an empty text or path, `0`, `u32::MAX` or `-1`; convert where a file is read or written.
  - A value that counts only when a `bool` is set, or only for some kinds, goes into an `Option` or an enum with data.
  - No `bool` parameter that a caller cannot read; use an enum or two functions.
  - Values that belong together are one list of structs, not lists side by side; a group of fixed size is an array.
  - A type that saved files hold may change too: an upgrade step converts the old files (`save_game/upgrade.rs`).
- **Unsafe** (`unsafe-in-one-place`): Denied for the whole workspace.
  Where it cannot be avoided, one small file allows it and says for each use why it is sound.
- **Comments** say only what the code cannot.
- **Local-Only Content** (`local-only-content`): Non-redistributable assets and their derivatives stay in gitignored paths (`engine/content/local/`, `downloads/`, `scratch/`, ...), licenses beside them: never commit, upload or reference them.
- **Workflow** (`workflow`):
  - Pull requests target `main`, ready for review (draft only when unfinished or waiting on another).
    Regression fixes say `Fixes-regression-from: #N`; pure reformatting commits go in `.git-blame-ignore-revs`.
  - A pull request that touches what decides a pass (`.github/`, `.claude/`, `Cargo.toml` lints, ruff settings, `scripts/ci/`, `scripts/check/`, `tests/repository/`) says which check now lets more through, or that none does.
  - Worktrees go in `../PlanaEngine.worktrees/<name>/`, outputs in `scratch/`, builds in `target/`; delete leftovers, never gitignore them.
    Run git from the repository root, not `git -C`.
  - Keep `.claude`, `.codex` and `.gemini` session-start hooks identical.
  - Say what is measured and what is a guess; compare runs only with identical build, scene and content.

## 4. What a Module Finds Ready

- Data: `#[derive(Reflect)]` for what is saved, edited or inspected, `#[derive(NamedEnum)]` for closed sets (`#[named_enum(snake_case)]` for those that commands take), `#[derive(Component)]` for components.
  A JSON key is the field name, `half_extents_m`; names of types and enum values stay as in code, `Transform`, `Capsule` (`json-keys-from-names`).
  Default values are left out; a rename or removal adds a step to `tools/cli/src/old_content.rs`, which converts the files of games made before it (`old-content-converted`).
- Systems (`scheduled-systems`): All per-tick logic is a function added to the `Scheduler`; its parameters say what it reads and writes.
  Follow [the doors example](samples/showcase/src/interaction_showcase/doors.rs): `Query<(&A, &mut B), With<C>>`, `Res`, `Messages`, `Sender`, and `#[derive(SystemParam)]` to bundle them.
  [The showcase README](samples/showcase/README.md) lists which level's code shows which feature.
- Screens: rules and what is remembered are systems and resources; what a screen shows is a `#[derive(ViewModel)]` made by a function that only reads; what the player asks for is a `#[derive(UiActions)]` enum.
  Follow [the bag](samples/showcase/src/ui_showcase/bag.rs).
- Log lines: `log::info!`, `warn!`, `error!`; the crate's name is the category.
  `plana_core::logging::capture` gives a test the lines.
- Threads: `rayon`; work that no frame waits for goes through `plana_core::background::spawn`, not `rayon::spawn`.

## 5. Rules for Every Module

- `multiplayer-ready`: Simulation changes only in fixed-tick systems, with time, randomness (`TickRandom`), physics and input from the system's parameters; `Uuid`, not `EntityId`, outside the process (ARCHITECTURE 3.6).
- `tick-rate-from-time`: Step from `FixedTime`; limits per second, not per tick.
- `write-owner`: Engine-computed state is written only by its owner module, which holds the key (`OpenedBy`); others read it and send requests.
- `world-position-float64`: World positions are `WorldPosition`; only a difference from a nearby origin becomes `f32`.
- `headless-builds`: Everything builds and runs without a window and without a GPU.
- `tuning-single-source`: Shared values are a tuning (defaults in code, changes in `tuning/<name>.json`); per-kind values are component fields in prefabs; no profiles.
- `source-conventions`: Foreign axis and unit conversion only in the cooker's `axes.rs`.
- `game-projects`: `samples/` holds only the engine's samples, named in the root `Cargo.toml`; every other game lies outside the repository (`plana --new-game <folder>`).
  A game needs no engine edits; its content paths start with `engine://` or `game://`.
- `tests-with-every-change`: Tests in the crate's `tests/all/`, one test program per crate.
