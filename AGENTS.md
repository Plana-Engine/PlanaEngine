# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is a C++20 game engine (CMake + Ninja, vcpkg manifest mode, SDL3, Vulkan 1.3, VMA, Slang) targeting realistic PBR and NPR/Toon visuals.
Only AI agents edit its code.

This file is read in every session, so it holds only the everyday commands and the rules.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names; read the whole ROADMAP milestone only when changing its plan.

## Principles

Every rule below applies these; when a change or a new rule is unclear, decide by them.

- **No Path to a Mistake** (`no-path-to-mistake`): Leave no way to do a job wrongly.
  Remove the shortcut, alias or second way instead of documenting which one to avoid.
- **Force the Correct Implementation** (`force-correct`): Pick the highest rung that fits: a structure where the wrong code cannot be written > a compile error > a static check or test > a line in the docs.
- **Clear to a New Agent** (`clear-to-new-agent`): Code quality and consistency come first.
  Write so an agent with no history understands it at once: one way per job, the existing pattern over a new one, names that say what a thing is.
- **Guards Cost Too** (`guards-cost`): Guard only against mistakes that happened or are likely; every check is code to read and keep, and too many confuse.
  Drop a guard once the structure makes its mistake impossible.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build (window + DevTools + cooker + headless) + tests; -SkipTests for inner-loop edits
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug -SkipTests

# Pure headless build (no SDL3 / ImGui) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug
```

### Before a Pull Request
```powershell
# PC: merge origin/main, conflicts with other open PRs, format, windows-debug build, clang-tidy on changed files, the
# changed modules' tests; PASS/FAIL per step. CI runs the rest; -FullTests (whole suite), -Linux (WSL Linux build,
# tests, changed-line coverage) and -Mutation bring a CI step forward
powershell -ExecutionPolicy Bypass -File scripts/pre_pr_check.ps1
# Once per PC, for -Linux and -Mutation: the WSL distros of the Linux steps
powershell -ExecutionPolicy Bypass -File scripts/setup_wsl_checks.ps1
```

### CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset <preset>   # headless-{debug,release,sanitize-address,sanitize-thread}, windows-{debug,release}, linux-{debug,release}
scripts/build.sh [preset]            # Linux shortcut; defaults to headless-debug (Linux CI runs every headless-* preset)
```

### Formatting (clang-format 22.1.3, enforced in CI and by CTest `plana_coding_style_check`)
Install: Visual Studio "C++ Clang tools for Windows" component (bundles 22.1.3) or `pip install clang-format==22.1.3`.
Other major versions format differently: the CTest check skips the format part with a warning, and the scripts warn.
```bash
scripts/format.sh            # format all tracked C++, canonical JSON data, Markdown (one sentence per line) and Python files in place (Windows: scripts/format.ps1)
scripts/format.sh --check    # CI gate; exits non-zero on any unformatted file
```

### Run Specific Catch2 Tests
```powershell
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"   # ECS/schema/content static guardrails
.\build\windows-debug\bin\plana_tests.exe --list-tags      # every subsystem tag, e.g. "[render][toon]"
```

Everything else (release benchmarks, launcher, real-time recording, look-dev before/after, capture metadata, local scene smoke test, cooker, `plana.exe` headless/golden/MCP/DevTools runs, regenerating goldens): [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음).

---

## 2. Module Dependency Rules (Strict DAG)

Engine modules (`engine/<module>` = `plana::<module>`) form a strict DAG listed once in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).
Link a module `PRIVATE` unless your public headers include it, so a module's headers reach only targets that link it or get it through a `PUBLIC` chain (the compiler refuses the rest).
To depend on a new module, link it and add it to that list and the ARCHITECTURE 2.1 table; configure fails when the links, the list and the table disagree.
The ones agents trip over: `render` never depends on `world`/`physics`/`anim`; `asset` and `anim` never on `rhi`/`render`; `runtime` never on `agent`/`devtools`; `games/*` link only `gameplay` (their executable also its entry point: `cli_lib`, or `launch` in `PLANA_SHIPPING`), never the reverse.
Full table with what each module holds: [ARCHITECTURE 2.1](docs/ARCHITECTURE.md#21-모듈-의존성-표).

---

## 3. Coding & Architecture Rules

Rules come in three groups.
**3.1** only review catches: read it first and hold every change against it.
**3.2** fails a build, test or assert, but shapes a design, so know it before you design.
**3.3** is left to the style tools, whose failures name the rule and the fix.
Each rule has a slug; how rules are written, cited and dropped: `single-source-of-truth`.

### 3.1 Unchecked: Only Review Catches These

- **Single Source of Truth** (`single-source-of-truth`): Update `docs/ARCHITECTURE.md` and `docs/ROADMAP.md` in the same change when boundaries or milestone plans change.
  Rules stay short: a rule CI cannot catch goes in 3.1; a checked rule that shapes a design goes in 3.2 with its check; a style rule goes in 3.3 as its slug and check only; details go in the check's error message or ARCHITECTURE.
  Examples and procedures go in the check's comment or error message, or in a comment at the code they govern, never in both; ARCHITECTURE keeps only module boundaries, data flow and cross-module principles, never how a feature works.
  Cite a rule by its slug (AGENTS.md rule `header-isolation`), never a number; to drop a rule, delete it and fix every citation of its slug.
  Research notes go in `docs/research/`: reference only, never the source of a decision.
- **People and Agents Share Editor Commands** (`shared-editor-commands`): Every engine command (world edits, data-file values, run control, captures and replays) is one registered command that both DevTools and agents (`plana::agent`/MCP) reach: what an agent can do, a person can do, and the other way round.
  New DevTools actions call the agent tools; the current exceptions and the scope cap on hand-built UI are listed in ARCHITECTURE 3.6.
  Checked part: `scene_save` writes only the fields agents changed, `entity_spawn` refuses an existing uuid, tool kinds (query/edit/control) tested.
- **No Singletons for Simulation/Runtime** (`no-singletons`): `Runtime`, `World`, `AssetManager`, `PhysicsWorld`, `DevToolsSession`, `AgentDispatcher` and `AgentIpcServer` (and the planned `plana::net` objects) are instance-owned; inject ports/IDs through `RuntimeConfig`.
  Only process-global infrastructure (`Logger`, `Assert`, crash handler, `volk`, ref-counted `SDL_Init`) may be global.
  Checked part: two Runtimes stepped side by side end where each ends alone (`tests/runtime/TestTwoRuntimes.cpp`).
- **Tuning, Not Constants; Engine/Game Split** (`tuning-not-constants`): Never hardcode gameplay/physics tuning or balance constants in `.cpp`; expose them as `Tuning` JSON (terms `RuntimeConfig` / `Tuning` / `Hot Reload`: ARCHITECTURE 1).
  `engine/*` stays genre-agnostic and `STATIC`; title rules go in `games/` targets implementing `IGameModule` (`games/* -> engine/*`).
  An engine feature's pull request names where a later Stage in `docs/ROADMAP.md` uses it again; if none, build it in the game first.
  Checked part: dependency direction (`cmake/VerifyModuleDag.cmake`).
- **ECS State Placement** (`ecs-state-placement`): Per-entity data -> component (plain value struct); game-wide state that belongs to no entity -> a game resource (`world::GameResource`, declared in the system's view), never `IGameModule` members; shared balance -> `Tuning`; SDK handles/caches -> private tables of an engine service, keyed by `EntityId`, pruned by query each tick (no despawn hooks); what other modules read per entity -> a `*RuntimeComponent`, never a subsystem lookup.
  State a later tick reads back lives on the entity: what an engine system computes in its owner's `*RuntimeComponent` (rule `write-owner`), the game's in a field of its own component (large state: a `MarkRuntimeOnly()` component); engine services (`world::EngineService`) hold only caches whose loss never changes results.
  Link entities with `world::EntityRef`, never a bare `EntityId` or a name.
  Details, `FieldFlags` and field ranges: ARCHITECTURE 3.3.
  Checked part: any `EntityId` (member, container, optional) in a `*Component` struct (`cmake/CheckArchitecture.cmake`), structural changes in `Each` (assert), cache-reset tests (anim, physics).
- **One Axis Convention (Cameras Included)** (`axis-convention`): Right-handed, `+Y` up, meters; every entity (cameras and lights included) faces local `-Z` with local `+X` as its right (Bevy and Godot use the same).
  Code names directions with `core::Axis::Forward` / `Right` / `Up`, `TransformComponent::GetForward()` and the `core::YawForward` family, never with axis literals.
  Models are authored facing `+Z` (glTF) and the cooker turns them once on import.
  Details: ARCHITECTURE 3.3 (Axis Convention).
  Checked part: axis unit tests (`tests/core/TestAxisConvention.cpp`); scenes older than schema 5 are turned by `scripts/migrate_scenes.py`.
- **`Inspect()` & Clean Protocol Streams** (`inspect-and-clean-streams`): Major subsystems expose `core::Json Inspect() const` for the CLI and `plana::agent`.
  When JSON or MCP owns `stdout` (`--mcp`, `--inspect`, `--rpc`), call `core::Logger::SetConsoleEnabled(false)` before subsystem init.
- **Names Tools Cannot Pick** (`names`): Type suffixes have fixed meanings: `Config` = given at creation, fixed; `Params` = tuning profile values (hot reload, `tuning_patch`; `Gpu*Params` = shader constants); `Settings` = per-frame values the renderer or debug draw reads; `Description` = resource creation or binary record; `Options` = input of one call or command line; `State` = mutable runtime state; `Info` = read-only query result; `Request` = one-shot command sent with `World::SendRequest`; `Message` = event written with `World::WriteMessage`; `Resource` = game resource (`world::GameResource`).
  Undo = reverting person or agent edits (`UndoStack`), Rewind = moving the simulation back to an earlier tick, Replay = playing recorded input again; the M21 edit layer is `EditorCommand`, never a bare `Command` (ECS structural changes are `world::Commands`).
  Namespaces and directories are `lower_case` and match the CMake target.
  A constructor parameter that would shadow a member takes the `In` prefix (`Skeleton(InSkeleton)`); narrowing conversions are written as `static_cast`; angular velocities stay `f32`.
  Checked part: case, `Plana`/`plana_` prefixes, abbreviations (`BANNED_ABBREVIATIONS` in `cmake/CheckStyle.cmake`, `scripts/check_python_names.py`), unit suffixes on reflected fields (`tests/core/TestUnitSuffixes.cpp`), `core::Degrees`/`core::Radians` angles, fixed-width integers (`i32`, `u8`, `usize`; clang-tidy `custom-fixed-width-integers`), suffix synonyms (`cmake/CheckArchitecture.cmake`), `-Wshadow`/`-Wconversion`; each failure names the replacement.
- **Local-Only Content** (`local-only-content`): Assets whose license forbids redistribution and everything derived from them live only in gitignored paths (`content/local/<kind>/<asset>/`, `content/cooked/`, `build/`, `downloads/`, `scratch/`); never commit, upload or reference them from committed files.
  Each asset folder keeps the source readme and license.
  Tests and scripts that need them `SKIP` when missing; `scripts/smoke_scenes.ps1` opens local scenes after every Windows build (ARCHITECTURE 4.1).
  Checked part: CTest `plana_local_content_check` (committed data referencing `local/`).
- **Workflow** (`workflow`): Open every change as a pull request against `main`, ready for review.
  Open it as a draft only when it is unfinished or must not merge before another pull request (stacked or overlapping), and mark it ready (`gh pr ready <number>`) once it may merge; a draft never merges.
  CI runs the fast jobs on the pull request, and the merge queue runs every job (Windows and the sanitizers included) on it merged on top of `main` and merges it when that passes, so leave nothing for a human to merge.
  A pull request dropped from the queue failed there: read the queue run's failing job, fix, and push.
  On a PC, run `scripts/pre_pr_check.ps1` from the change's worktree before opening or pushing a pull request (merges `origin/main`, then checks it merges with the other open pull requests, format, windows-debug build, clang-tidy on changed files and the tests of the changed modules); CI runs the rest, including the full suite, the Linux build and changed-line coverage (`-FullTests`, `-Linux` run them on the PC).
  `build/` holds builds only (preset build dirs); git worktrees go next to the repository, in `../PlanaEngine.worktrees/<name>/`, never inside it; outputs (captures, comparison images, videos, logs, temporary files) go to `scratch/` at the repository root, which may be emptied at any time.
  Worktrees are deleted (`git worktree remove`) once their change merges or is dropped; never hide leftovers with `.gitignore`.
  A PR fixing a bug an earlier PR introduced adds a `Fixes-regression-from: #N` line to its description (feeds `scripts/ci/quality_trend.py`); a pure reformatting commit goes in `.git-blame-ignore-revs`.
  Reports say which claims were measured and which are guesses, and runs are compared only with the same inputs (build, scene, content).
  `scripts/clean_build.py` lists leftover worktrees and leftovers under `build/` and `scratch/` (remove them by hand after checking the list); `--remove-finished-worktrees`, which PC sessions run at start (`.claude/settings.json`, `.codex/hooks.json` and `.gemini/settings.json` hooks, kept identical), removes clean worktrees whose branch merged and those branches, never unpushed branches; `--remove-empty-dirs` removes empty folders outside `.git` and git-ignored folders.
  On a PC, run git from the repository root in the forms `.claude/settings.json` pre-allows (`git fetch --prune`, `git worktree remove`, `git branch -d`), not `git -C <path>`.
  Checked part: `scripts/clean_build.py --warn` (launcher header, end of `scripts/pre_pr_check.ps1`) warns when finished worktrees or 5 GB of leftovers pile up.

### 3.2 Checked: Know These Before Designing

- **Multiplayer-Ready Basics** (`multiplayer-ready`): Keep the three principles of ARCHITECTURE 3.5 (`plana::net`): simulation state (anything gameplay, physics or the network reads) changes only in fixed-tick systems, and only visual-only caches nothing reads back (particles) may advance per rendered frame; anything stored or sent outside the process names entities by `Uuid`; gameplay reads input only as named actions/axes from `InputFrame`.
  Game code gets no clock, threads, files, environment, unseeded random or mutable global state: read the `world::FixedTime` resource, `MakeTickRandom` of the view and the `gameplay::GamePhysics` service, each declared in the system's `Reads`.
  **Checked:** `cmake/CheckArchitecture.cmake` and clang-tidy `custom-game-*` on `games/*`, `GamePhysics` surface, agent RPCs refuse `entity_id`, assert on undefined input names.
- **All Per-Tick Logic Is a Scheduled System** (`scheduled-systems`): Engine and game logic run only as named systems on `world::SystemScheduler` (`<module>.<system>`; games `<project_name>.<system>`, added through the `GameSystemRegistrar` of `IGameModule::OnRegisterSystems`), never as calls added to `Runtime::StepFrame`.
  A system is a free function taking one view, `world::SystemWorld<Reads<...>, Writes<...>, Sends<...>, Takes<...>>` (a game's is `gameplay::GameWorld`, the same view with the game's rules), and reaches the World only through it: components, resources, engine services (`world::EngineService`) and messages it declares, requests it sends or takes; a helper takes a narrower view, which the system's converts to.
  An engine module registers its systems with a stage only (`world::MakeSystem` in its register function), the runtime's stage table (`SystemScheduler::SetEngineOrder`) orders them, and games order theirs against them with `After`/`Before`.
  `Runtime::RegisterFrameHook` (before the ticks, before rendering) is only for tools and tests that observe frames; a test that acts inside a tick adds a system.
  Details: ARCHITECTURE 3.3 (`SystemScheduler`).
  **Checked:** the view at compile time (undeclared types, writes to `Reads` types, owned components without the owner's `WriteKey`, requests not in `Sends`/`Takes`), `GameSystemRegistrar` (game rules, fixed-tick stages, name prefix).
  Engine field writes through `TryGet` pointers: rule `write-owner`.
- **Engine State Has One Writer** (`write-owner`): What an engine system computes lives only in a `*RuntimeComponent` that names the game component it follows with `using RuntimeOf = ...;` (`CharacterControllerComponent` -> `CharacterControllerRuntimeComponent`; a world-space result is `Global<Name>Component`, `TransformComponent` -> `GlobalTransformComponent`), runtime only, added and removed by its owner module (`MatchRuntimeComponents`).
  It declares `using WriteKey = <Module>WriteKey;`, one key per owner module defined only in that module's `src/` (`AnimationWriteKey`, `PhysicsWriteKey`), and `World` hands out a writable one (`AddOrReplace`, `GetOrAdd`, `TryGet`, `Remove`), or makes a view that writes it, only for that key, so other modules read it and command it with a request (`World::SendRequest`); name-based writes (agent patches, scene loads, DevTools) refuse it.
  `Transform` has one owner per entity: physics for what it moves (`physics::TransformMovedByPhysics`: a dynamic body, a character, an active ragdoll; others send `physics::TeleportRequest`, and a body's velocity is `RigidBodyRuntimeComponent`, changed with `physics::SetVelocityRequest`), otherwise the one module that moves it.
  A camera's `Projection` and `Camera` belong to whoever drives that camera (its rig, the timeline or the game); a game turns a rig with `gameplay::CameraAimRequest`.
  Every other component without a write key is the game's alone: engine systems never write it.
  **Checked:** the compiler (`world::OwnedComponent`, `world::RuntimeComponent`, the view's `WriteKey`, `GameWorld` refuses it in `Writes<...>`), `World::RegisterComponent` (a `*Runtime` name goes with `RuntimeOf` and a `WriteKey`, and only those and `Global*` components have a `WriteKey`), `cmake/CheckArchitecture.cmake` (a `*WriteKey` is defined only under `engine/*/src`), `tests/runtime/TestWriteOwnerAudit.cpp` (engine systems change no field of a component without a write key while scenes play; one module writes each entity's `Transform`, `Projection` and `Camera`).
- **Header Isolation** (`header-isolation`): Public headers (`engine/*/include/**`, `tools/*/include/**`) include no OS/SDK/third-party headers; keep them in `.cpp` files behind PIMPL or opaque handles.
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Vulkan Stays in `engine/rhi/src`** (`vulkan-in-rhi`): Only `engine/rhi/src/` includes, names or links Vulkan/volk/VMA; everything else speaks `rhi::` types (add a neutral `rhi::` type or call, or a `DeviceProperties::Supports*` flag when other APIs lack it).
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Headless Builds** (`headless-builds`): Every subsystem compiles and passes tests with both `PLANA_HEADLESS_ONLY=ON` and `OFF`.
  **Checked:** CI builds and tests `headless-*` and `windows-*` presets.
- **Exceptions Only at Throwing Calls** (`exception-boundary`): Code in `engine/`, `tools/` and `games/` never `throw`s; failures are return values: `core::Result<T>` (`core/Result.h`) when a call can fail for more than one reason, `bool`, `std::optional` or `nullptr` for a lookup with one way to fail (`TryGet`, `Find*`), never `bool` with a `std::string& OutError` out-parameter.
  `try`/`catch` only wraps a call that throws by design (the standard library, an external SDK, a destructor's `Shutdown()`, a process entry point) to turn it into that return value or a log line.
  JSON is `core::Json` (`core/Json.h`): readers check the type and never throw; the engine's own formats are read with `core::JsonObjectReader`.
  Details: ARCHITECTURE 3.1.
  **Checked:** `throw` and `try` outside the per-file allowlist, `std::string& OutError` parameters, and nlohmann/json outside `engine/core/src`, in `cmake/CheckArchitecture.cmake`.
- **Interface-Only Inheritance** (`interface-only-inheritance`): Components and gameplay data are plain structs; derive only from `I*` interfaces (virtual functions only, no data), make every derived type `final` and keep the base clause on the declaration line; third-party bases (`JPH::`, `Catch::`) only in `src/`/`tests/` adapters.
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Tuning Values Have One Source** (`tuning-single-source`): Code holds only a tuning domain's default values; named profiles live only in its JSON under `content/config/`, whose default profile equals the struct defaults (change both in one commit; a new config file joins the audit).
  Details: ARCHITECTURE 3.3 (`ProfileTuningStore`).
  **Checked:** CTest static config audit.
- **JSON Keys Come From C++ Names** (`json-keys-from-names`): A reflected field is registered as `.Field("Member", &Type::Member)` (`"Outer.Inner"` when nested) and its snake_case JSON key (`chassis_mass_kg`) is derived, the only spelling files, patches and agents accept; hand-written JSON (spring_bone, surface_materials, input_actions, animation_graph) uses snake_case keys too, and renaming or removing a field adds its old key to `scripts/migrate_scenes.py`.
  Enum values are written as the enumerator name (`"LitPbr"`, `core::EnumName`), never integers or an `XToString` switch, and a `switch` over an engine enum lists every enumerator with no `default:`.
  C++ writes JSON with `core::ToCanonicalJsonText` (never `dump(2)`), one-line wire messages (JSON-RPC, MCP, ACP) with `core::ToCompactJsonText`.
  **Checked:** `core::JsonKeyFromCppName`, name = member in `cmake/CheckArchitecture.cmake`, clang-tidy `custom-enum-switch-default`.
  **Unchecked:** hand-written JSON, old keys in the migrator, JSON writing.
- **Foreign Conventions in One File** (`source-conventions`): Axis, handedness and unit conversions from MMD (PMX/VMD), Unity (VRM 0.x) and the turn of +Z-facing glTF to the engine's -Z live only in `tools/cooker/include/plana/cooker/SourceConventions.h`; the cooker calls its `conventions::` functions, each with a known-answer case in `tests/cooker/TestSourceConventions.cpp`.
  **Checked:** `cmake/CheckArchitecture.cmake`, known answers (C++ and `tests/scripts/test_pmx_converter.py`).
  **Unchecked:** Python converters.
- **Game Projects & Content Roots** (`game-projects`): A game or sample is `games/<name>/` with `plana_project.json` and a CMakeLists.txt calling `plana_add_game_project()`, never edits to engine, top-level CMake or launcher files; content paths and cooked asset keys start with `engine://` or `game://`, and a scene that needs game rules lives in that game's `content/scenes/`.
  Details: ARCHITECTURE 3.5 (game project descriptor, `required_game_module`), 3.6 (VFS).
  **Checked:** `cmake/PlanaGameProject.cmake`, CTest `plana_content_paths_check`.
- **Tests With Every Change** (`tests-with-every-change`): Every feature or bugfix adds Catch2 tests in `tests/<module>/`, named like the engine or tools module it tests (a game's in `tests/games/<name>/`; shared helpers only in `tests/support/`); a test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)`, never `SUCCEED`/`WARN` + `return`.
  Temp files and folders come only from `tests/support/TestTemporaryPath.h`, so worktrees running tests at once never collide.
  A green CI run is the reference result.
  **Checked:** GPU-unavailable tests fail on CI; `temp_directory_path()` in tests (`cmake/CheckArchitecture.cmake`); tests must run 80% of the changed engine, tools and games lines (a line that starts a `PLANA_LOG_*` call does not count) and notice 60% of the Mull mutants planted on them (Linux CI, `scripts/ci/mutation_changed_lines.py`).
  **Unchecked:** whether the tests check the right results.

### 3.3 Left to the Style Tools

Run `scripts/format.ps1` before committing and `scripts/pre_pr_check.ps1` before pushing; CI runs the rest.
These rules live in their checks, and each failure names the rule and how to fix it: `mechanical-formatting` (`scripts/format.sh --check`, CTest `plana_coding_style_check`), `auto-when-obvious` (clang-tidy `custom-explicit-numeric-type`), `no-milestone-labels` (`cmake/CheckArchitecture.cmake`), `doc-paths-exist` (CTest `plana_doc_paths_check`), `function-size` (clang-tidy `readability-function-size`, marker count in `cmake/CheckArchitecture.cmake`).
