# AGENTS.md — PlanaEngine AI Agent Guide

C++23 game engine (CMake, vcpkg, SDL3, Vulkan 1.3, Slang) for PBR and Toon visuals; only AI agents edit its code.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names.

## 1. Principles (decide by these when unclear)

- **No Path to a Mistake** (`no-path-to-mistake`): One way per job; remove a second way instead of documenting which to avoid.
  Fix causes in the structure, with no exception for one function, scene or test; if that seems impossible, explain why and get the user's OK first.
  The engine optimizes by itself: never an optimization that a person or agent picks or switches on, nor a second, faster way beside the normal one (graphics quality chosen by the player is fine).
  It saves only on what is seen; it never changes a game result such as movement, collision or damage.
- **Force the Correct Implementation** (`force-correct`): Structure where wrong code cannot be written > compile error > check or test > a line in the docs.
- **Clear to a New Agent** (`clear-to-new-agent`): Follow the existing pattern over a new one; names say what a thing is.
- **Guards Cost Too** (`guards-cost`): Guard only against mistakes that happened or are likely, and drop a guard once the structure prevents its mistake.

## 2. Commands

```powershell
# Windows PC (also windows-release, headless-debug; -SkipTests for inner-loop edits)
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-debug
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"   # tests by tag; --list-tags shows all
powershell -ExecutionPolicy Bypass -File scripts/check/format.ps1  # before committing
powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1  # after committing, in the change's worktree
```

```bash
# Claude cloud / Linux
scripts/cloud/vcpkg.sh cmake --preset headless-debug  # cloud configure (downloads the prebuilt ports and compiler cache)
cmake --workflow --preset headless-debug
scripts/check/format.sh  # before committing (clang-format 22)
```

Everything else: [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음).

## 3. Rules Only Review Catches

Hold every change against these; cite rules by slug.

- **Module DAG**: Link modules `PRIVATE` unless a public header includes them; a new dependency also goes in [cmake/ModuleDependencies.cmake](cmake/ModuleDependencies.cmake) and the ARCHITECTURE 2.1 table.
- **Docs** (`single-source-of-truth`): Update ARCHITECTURE (boundaries, reasons) and ROADMAP in the change that alters them.
  Rule details go in check messages; dropping a rule means fixing every citation of its slug.
  `docs/research/` never decides anything.
- **One Command for People and Agents** (`shared-editor-commands`): Every engine command is one `EditorCommand` that both Editor and MCP call (ARCHITECTURE 3.7).
- **No Singletons** (`no-singletons`): Objects are instance-owned and injected; only process infrastructure (`Logger`, crash handler, `volk`) is global.
- **Engine/Game Split** (`tuning-not-constants`): No gameplay, physics or balance numbers in `.cpp` (`tuning-single-source`); `engine/*` stays genre-agnostic.
  An engine feature's pull request names the later ROADMAP Stage that reuses it; if none, it belongs in the game.
- **State Placement** (`ecs-state-placement`, why: ARCHITECTURE 3.3): State read on a later tick lives in components (large: `MarkRuntimeOnly()`), game-wide state in `world::GameResource`, never `IGameModule` members.
  A `world::EngineService` holds only SDK handles and caches whose loss changes no result, and systems only read it; `Writes<>` takes one with a snapshot or `OutsideSimulation` (`plana/world/EngineService.h`).
  Outputs for other modules go in the owner's `*RuntimeComponent`.
  Link entities with `world::EntityRef`, never an `EntityId` or a name.
- **Axes** (`axis-convention`): Right-handed, `+Y` up, meters; everything, cameras and lights too, faces local `-Z` with `+X` right.
  Use `core::Axis::*`, `GetForward()`, `core::YawForward`, not literals; JSON rotations are degrees `[pitch, yaw, roll]`, +pitch looks up, +yaw turns left.
- **Names** (`names`):
  - Type suffixes: `Config` given when a system or data is created, then never changed; `Params` tuning, Editor command arguments, values code computes and passes on, or `Gpu*Params`; `Settings` player choices, one render effect's values (saved or per frame), or this frame's debug drawing; `Description` what one resource or asset is made from, or a binary record; `Options` one call or CLI; `State` mutable runtime; `Info` query result; `Request` `SendRequest`; `Message` `WriteMessage`; `Resource` `GameResource`; `Item` array element or `UiList` row.
  - Undo reverts an edit (`UndoStack`), Rewind rolls back simulation, Replay plays recorded input; never a bare `Command` (`EditorCommand`, or `world::Commands` for ECS structural edits).
  - A constructor parameter that shadows takes `In` (`InSkeleton`); angular velocities stay `f32`.
- **Typed Names and Paths** (`string-ids`): Compared names are `core::StringId`, stored content paths `core::AssetPath` types, closed sets enums; `std::string` is for the rest.
- **Absence Is in the Type** (`absence-in-type`): May be missing = `std::optional<T>` or `T*` (functions `Find*`/`TryGet*`); always there = `T&` (`Get*`).
  Tests read a maybe-missing value with `test::ValueOf`, never `value_or`.
- **Local-Only Content** (`local-only-content`): Non-redistributable assets and their derivatives stay in gitignored paths (`content/local/`, `downloads/`, `scratch/`, ...), licenses beside them: never commit, upload or reference them; tests that need them `SKIP`.
- **Workflow** (`workflow`):
  - Pull requests target `main`, ready for review (draft only when unfinished or waiting on another).
    Regression fixes say `Fixes-regression-from: #N`; pure reformatting commits go in `.git-blame-ignore-revs`.
  - A pull request that touches what decides a pass (`.github/`, `.claude/`, `cmake/`, `CMakeLists.txt`, `CMakePresets.json`, clang/ruff settings, `scripts/ci/`, `scripts/check/`, `[guardrails]` tests) says which check now lets more through, or that none does.
  - Worktrees go in `../PlanaEngine.worktrees/<name>/`, outputs in `scratch/`, builds in `build/`; delete leftovers, never gitignore them.
    Run git from the repository root, not `git -C`.
  - Keep `.claude`, `.codex` and `.gemini` session-start hooks identical.
  - Say what is measured and what is a guess; compare runs only with identical build, scene and content.

## 4. Rules the Build and Checks Enforce

Know these before designing; the errors explain the fix.

- `multiplayer-ready`: Simulation changes only in fixed-tick systems, with time, randomness, physics and input from the system's view; `Uuid`, not `EntityId`, outside the process (ARCHITECTURE 3.6).
- `tick-rate-from-time`: Step from `world::FixedTime`; limits per second, not per tick.
- `scheduled-systems`: All per-tick logic is a named system (a free function taking one view), never a call added to `Runtime::StepFrame`.
- `write-owner`: Engine-computed state is written only by its owner module; others read it and send requests (`physics::TeleportRequest` for a body's `Transform`).
- `world-position-float64`: World positions are `core::WorldPosition64`; only a difference from a nearby origin becomes `float`.
- `header-isolation`, `vulkan-in-rhi`: No OS, SDK or third-party include in public headers; Vulkan only in `engine/rhi/src/`.
- `headless-builds`: Everything builds with `PLANA_HEADLESS_ONLY` `ON` and `OFF`.
- `exception-boundary`: No exceptions; return `core::Result<T>`, or `optional`/`bool` for a single failure reason.
- `interface-only-inheritance`: Derive only from pure `I*` interfaces, as `final`.
- `tuning-single-source`: Shared values are a `world::TuningResource` (defaults in code, changes in `tuning/<name>.json`); per-kind values are component fields in prefabs; no profiles.
- `json-keys-from-names`: JSON keys are exactly the C++ names (`MeshAssetPath`), so one search finds both; default values are left out, and renames go in `scripts/content/migrate_scenes.py`.
- `source-conventions`: Foreign axis and unit conversion only in the cooker's `SourceConventions.h`.
- `game-projects`: Games live in `games/<name>/` (`scripts/dev/new_game.py`) with no engine or root CMake edits; content paths start with `engine://` or `game://`.
- `tests-with-every-change`: Catch2 tests in `tests/<module>/` or `tests/games/<name>/`; without a GPU call `PLANA_TEST_GPU_UNAVAILABLE`.
- Style (format scripts and CI): `mechanical-formatting`, `auto-when-obvious`, `no-milestone-labels`, `enum-switch-no-default`, `doc-paths-exist`, `function-size`.
