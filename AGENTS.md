# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is a C++23 game engine (CMake + Ninja, vcpkg manifest mode, SDL3, Vulkan 1.3, VMA, Slang) targeting realistic PBR and NPR/Toon visuals.
Only AI agents edit its code.

This file is read in every session, so it holds only everyday commands and rules.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names; read a whole ROADMAP milestone only when changing its plan.

## Principles

Every rule below applies these; when a change or a new rule is unclear, decide by them.

- **No Path to a Mistake** (`no-path-to-mistake`): Leave no way to do a job wrongly.
  Remove the shortcut, alias or second way instead of documenting which one to avoid.
  Bug fixes too: no exception for one function, scene or test and no hidden condition; fix the cause in the structure, and when that seems impossible, explain why and get the user's OK first.
- **Force the Correct Implementation** (`force-correct`): Pick the highest rung that fits: a structure where the wrong code cannot be written > a compile error > a static check or test > a line in the docs.
- **Clear to a New Agent** (`clear-to-new-agent`): Code quality and consistency come first.
  Write so an agent with no history understands it at once: one way per job, the existing pattern over a new one, names that say what a thing is.
- **Guards Cost Too** (`guards-cost`): Guard only against mistakes that happened or are likely; every check is code to read and keep, and too many confuse.
  Drop a guard once the structure makes its mistake impossible.

---

## 1. Quick Commands (Configure → Build → Test)

```powershell
# Windows (PowerShell — auto-loads VS x64 Dev Shell); -SkipTests for inner-loop edits
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-debug
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-debug -SkipTests
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset headless-debug

# After formatting and committing on a PC, before pushing or opening a pull request (CI runs the rest)
powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1

# Specific Catch2 tests
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"   # ECS/schema/content static guardrails
.\build\windows-debug\bin\plana_tests.exe --list-tags      # every subsystem tag, e.g. "[render][toon]"
```

```bash
# Linux / Developer Shell / Claude cloud
cmake --workflow --preset <preset>   # headless-{debug,release,sanitize-address,sanitize-thread}, windows-{debug,release}
scripts/cloud/vcpkg.sh cmake --preset headless-debug   # Claude cloud session: prebuilt vcpkg ports (needs PLANA_PACKAGES_TOKEN)

# Formatting (clang-format 22.1.3; Windows: scripts/check/format.ps1)
scripts/check/format.sh            # formats tracked C++, canonical JSON, Markdown (one sentence per line) and Python
scripts/check/format.sh --check    # CI gate
```

Everything else (benchmarks, launcher, recording, look-dev, cooker, `plana.exe` headless/golden/MCP/Editor, goldens): [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음).

---

## 2. Module Dependency Rules (Strict DAG)

Engine modules (`engine/<module>` = `plana::<module>`) form a strict DAG listed once in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).
Link a module `PRIVATE` unless your public headers include it.
To add a dependency, link it and update that list and the ARCHITECTURE 2.1 table together.
Common pitfalls: `render` never depends on `world`/`physics`/`anim`; `asset` and `anim` never on `rhi`/`render`; `runtime` never on `agent`/`editor`; `games/*` link only `gameplay` (their executable also `cli_lib`, or `launch` in `PLANA_SHIPPING`), never the reverse.
Full table: [ARCHITECTURE 2.1](docs/ARCHITECTURE.md#21-모듈-의존성-표).

---

## 3. Coding & Architecture Rules

**3.1** only review catches: hold every change against it.
**3.2** is enforced by build/test/checks, but shapes design: know it before designing.
**3.3** is left to style tools, whose errors name the rule and fix.
Cite rules by slug (AGENTS.md rule `header-isolation`), never by number.

### 3.1 Unchecked: Only Review Catches These

- **Single Source of Truth** (`single-source-of-truth`): Update `docs/ARCHITECTURE.md` and `docs/ROADMAP.md` in the same change when boundaries or milestone plans change.
  Keep rules short here; put examples and procedures in check error messages; keep ARCHITECTURE to module boundaries, data flow and cross-module principles, never feature how-tos.
  To drop a rule, delete it and fix every citation of its slug.
  `docs/research/` is reference only, never the source of a decision.
- **People and Agents Share Editor Commands** (`shared-editor-commands`): Every engine command (world edits, data-file values, run control, captures, replays) is one registered command reachable by both Editor and agents (`plana::agent`/MCP).
  New Editor actions call the agent tools; the UI scope cap lives in ARCHITECTURE 3.7.
- **No Singletons for Simulation/Runtime** (`no-singletons`): `Runtime`, `World`, `AssetManager`, `PhysicsWorld`, `EditorSession`, `EditorCommandRegistry`, `AgentDispatcher`, `AgentIpcServer` (and planned `plana::net` objects) are instance-owned; inject ports/IDs through `RuntimeConfig`.
  Only process-global infrastructure (`Logger`, `Assert`, crash handler, `volk`, ref-counted `SDL_Init`) may be global.
- **Tuning, Not Constants; Engine/Game Split** (`tuning-not-constants`): Never hardcode gameplay/physics tuning or balance constants in `.cpp` (see `tuning-single-source`).
  `engine/*` stays genre-agnostic and `STATIC`; title rules go in `games/` implementing `IGameModule`.
  An engine feature's pull request names where a later Stage in `docs/ROADMAP.md` reuses it; if none, build it in the game first.
- **ECS State Placement** (`ecs-state-placement`) (why: ARCHITECTURE 3.3):
  - Per-entity data → plain value component; state read back on a later tick lives on the entity (large state: `MarkRuntimeOnly()` component).
  - Game-wide state → `world::GameResource` (declared in the system's view), never `IGameModule` members; shared balance → `Tuning` (`tuning-single-source`).
  - SDK handles/caches → private tables on a `world::EngineService` keyed by `EntityId`, pruned each tick, whose loss never changes results; per-entity outputs for other modules → owner's `*RuntimeComponent` (`write-owner`), never a subsystem lookup.
  - Entity links → `world::EntityRef`, never a bare `EntityId` or name.
- **One Axis Convention (Cameras Included)** (`axis-convention`): Right-handed, `+Y` up, meters; every entity (cameras and lights included) faces local `-Z` with local `+X` right.
  Use `core::Axis::Forward` / `Right` / `Up`, `TransformComponent::GetForward()` and `core::YawForward`, never axis literals.
  JSON rotations are degrees `[pitch, yaw, roll]` (right-hand rule: +pitch tilts `-Z` up, +yaw turns left), applied yaw → pitch → roll (`core::QuatFromPitchYawRollDeg`); details in ARCHITECTURE 3.3.
- **Names Tools Cannot Pick** (`names`):
  - Fixed type suffixes: `Config` (creation-time, fixed), `Params` (tuning resource / `Gpu*Params` shader constants), `Settings` (per-frame render/debug), `Description` (creation or binary record), `Options` (single call or CLI input), `State` (mutable runtime state), `Info` (read-only query result), `Request` (`World::SendRequest`), `Message` (`World::WriteMessage`), `Resource` (`world::GameResource`), `Item` (game-resource array element / `UiList` row).
  - Operations: Undo = person/agent edit revert (`agent::UndoStack`, one `UndoStep` per edit; never bare `Command`), Rewind = simulation rollback, Replay = recorded input playback, ECS structural edits = `world::Commands`.
  - Conventions: namespaces/directories are `lower_case` matching the CMake target; shadowing constructor parameters take `In` prefix (`Skeleton(InSkeleton)`); angular velocities stay `f32`.
- **Names Are StringIds** (`string-ids`): Compared/looked-up names (input actions, tuning, animation states, systems, component/request/message types) are `core::StringId` (`"jump"_id` in code, `core::StringId::FromText` from data).
  Content paths kept in components, requests, tuning or parsed data are typed `core::AssetPath` (`core::MeshPath`, `core::PrefabPath`); other paths, logs and UI text stay `std::string`; closed engine-known sets are enums.
- **Absence Is in the Type** (`absence-in-type`): A value that may be missing is `std::optional<T>` (handle types keep `IsValid()`), an object that is always there is `T&`, and `T*` means "may be null".
  A `T*` parameter accepts `nullptr`; a never-null member is a pointer only when its object must be reassigned, and is set from a `T&`.
  A function returning a pointer to an object is named `Find*`/`TryGet*`, never `Get*` (`custom-pointer-getter-name`); a check never reads a value with `value_or` (`custom-assertion-value-or`): compare the JSON field itself or read it with `test::ValueOf`, which fails when the value is missing.
- **Local-Only Content** (`local-only-content`): Non-redistributable assets and everything derived from them live only in gitignored paths (`content/local/<kind>/<asset>/`, `content/cooked/`, `build/`, `downloads/`, `scratch/`); never commit, upload or reference them from committed files, and keep each asset's readme/license in its folder.
  Tests/scripts needing them `SKIP` when missing; `scripts/dev/smoke_scenes.ps1` checks local scenes after Windows builds (ARCHITECTURE 4.1).
- **Workflow** (`workflow`):
  - Pull requests: every change targets `main` ready for review (merge queue tests and merges it); use draft only when unfinished or waiting on another pull request; stack dependent changes (`scripts/check/check_pr_stack.py`); on a PC format (`scripts/check/format.ps1`), commit, then run `scripts/check/pre_pr_check.ps1` from the change's worktree before opening/pushing; add `Fixes-regression-from: #N` on regression fixes and put pure reformatting commits in `.git-blame-ignore-revs`.
  - Weakened checks: a pull request that changes a file deciding what passes (`.github/`, `.claude/`, `.clang-tidy`, `.clang-format`, `cmake/Check*.cmake`, `cmake/VerifyModuleDag.cmake`, `cmake/ClangTidyCustomChecks.yaml`, `cmake/*SanitizerSuppressions.txt`, `CMakeLists.txt`, `CMakePresets.json`, `pyproject.toml`, `scripts/ci/`, `scripts/check/`, tests tagged `[guardrails]`) says in its description which check now lets more through, or that none does.
  - Workspace: put worktrees in `../PlanaEngine.worktrees/<name>/`, outputs in `scratch/`, builds only in `build/`; delete leftovers (`scripts/dev/clean_build.py`; keep `.claude`, `.codex` and `.gemini` session-start hooks identical), never hide them in `.gitignore`; on a PC run git from the repo root in `.claude/settings.json`-allowed forms, not `git -C <path>`.
  - Reports: distinguish measured claims from guesses, and compare runs only with identical inputs (build, scene, content).

### 3.2 Checked: Know These Before Designing

- **Multiplayer-Ready Basics** (`multiplayer-ready`): Follow ARCHITECTURE 3.6: mutate simulation state only in fixed-tick systems, identify entities outside the process by `Uuid`, read gameplay input only as named actions, and get time/randomness/physics only from the game view (`world::FixedTime`, `MakeTickRandom`, `gameplay::GamePhysics`).
- **Tick Rate Is a Setting** (`tick-rate-from-time`): Read the step from `world::FixedTime` (each game's `fixed_tick_hz`, or `core::DefaultFixedTickHz`) and express limits per second, never per tick; fixed 60 Hz reference rates use a named `...Hz` constant.
- **All Per-Tick Logic Is a Scheduled System** (`scheduled-systems`): Run all engine and game logic as named systems on `world::SystemScheduler` (`<module>.<system>`, games `<project_name>.<system>`), each a free function taking one declared view (`world::SystemWorld<Reads, Writes, Sends, Takes>` or `gameplay::GameWorld`); never add calls to `Runtime::StepFrame`.
  Engine systems declare a stage only (ordered by the runtime's stage table); game systems order with `After`/`Before`, and the schedule does not build while two systems of a stage share written data without an order (ARCHITECTURE 3.3).
- **Engine State Has One Writer** (`write-owner`): Engine-computed state lives only in its owner's `*RuntimeComponent` (`using RuntimeOf = ...;`, world-space `Global*`), written with that module's `WriteKey`; others read it and command via requests.
  `Transform` has one owner per entity (physics for bodies it moves, others send `physics::TeleportRequest`), and a camera's `Projection`/`Camera` belong to whoever drives it; components without a write key belong to the game.
- **World Positions Stay Double** (`world-position-float64`): Keep world positions in `core::WorldPosition64` and make them `float` only as a difference from a nearby origin (camera, listener, the entity a shot or path is relative to: `ToCameraRelative`/`OffsetFrom`), never one coordinate or `ToDVec3()` on its own; shaders see world positions wrapped to `WorldPatternPeriodM` (ARCHITECTURE 대규모 좌표계).
- **Header Isolation** (`header-isolation`): Public headers (`engine/*/include/**`, `tools/*/include/**`) include no OS/SDK/third-party headers; hide them in `.cpp` via PIMPL or opaque handles.
- **Vulkan Stays in `engine/rhi/src`** (`vulkan-in-rhi`): Only `engine/rhi/src/` includes, names or links Vulkan/volk/VMA; everything else uses neutral `rhi::` types/calls or `DeviceProperties::Supports*`.
- **Headless Builds** (`headless-builds`): Every subsystem compiles and passes tests with both `PLANA_HEADLESS_ONLY=ON` and `OFF`.
- **No Exceptions** (`exception-boundary`): `engine/`, `tools/` and `games/` build without C++ exceptions (tests enable them for Catch2): multi-reason failures return `core::Result<T>` via `core::Fail`, single-reason lookups return `bool`/`std::optional`/`nullptr`, JSON is `core::Json` (ARCHITECTURE 3.1).
- **Interface-Only Inheritance** (`interface-only-inheritance`): Components and gameplay data are plain structs; derive only from pure `I*` interfaces and mark every derived type `final` (third-party bases only in `src/`/`tests/` adapters).
- **Tuning Values Have One Source** (`tuning-single-source`): Shared game values live in a read-only `world::TuningResource` with defaults in code and overrides only in `config/<name>.json` (`world::SaveTuningFile`); per-entity-kind values belong on components in prefabs, never tuning profiles (ARCHITECTURE 3.3).
- **JSON Keys Come From C++ Names** (`json-keys-from-names`): Register reflected fields as `.Field("Member", &Type::Member)` (deriving snake_case keys), write enums by enumerator name (`core::EnumName`), and omit default-valued fields; also enforce snake_case keys and omitted defaults in hand-written JSON (`*.animgraph.json`, `*.particle.json`), and add renamed/removed keys to `scripts/content/migrate_scenes.py`.
- **Foreign Conventions in One File** (`source-conventions`): Keep all MMD (PMX/VMD), Unity (VRM 0.x) and +Z glTF axis/handedness/unit conversions in `tools/cooker/include/plana/cooker/SourceConventions.h` (with known-answer tests, and keep Python converters consistent).
- **Game Projects & Content Roots** (`game-projects`): Add games or samples under `games/<name>/` via `plana_project.json` + `plana_add_game_project()` without editing engine, root CMake or launcher files; prefix content/cooked paths with `engine://` or `game://`, and keep game-rule scenes in that game's `content/scenes/` (ARCHITECTURE 3.6, 3.7).
- **Tests With Every Change** (`tests-with-every-change`): Add Catch2 tests in `tests/<module>/` (games in `tests/games/<name>/`; shared helpers only in `tests/support/`) verifying actual behavior; call `PLANA_TEST_GPU_UNAVAILABLE(Reason)` when GPU/`Runtime` cannot start (never `SUCCEED`/`WARN` + `return`).

### 3.3 Left to the Style Tools

Run `scripts/check/format.ps1` (or `scripts/check/format.sh`) before committing; CI enforces the rest, and each failure names the rule and fix: `mechanical-formatting`, `auto-when-obvious`, `no-milestone-labels`, `enum-switch-no-default`, `doc-paths-exist`, `function-size`.
