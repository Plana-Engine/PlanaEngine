# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is a C++23 game engine (CMake + Ninja, vcpkg manifest mode, SDL3, Vulkan 1.3, VMA, Slang) targeting realistic PBR and NPR/Toon visuals.
Only AI agents edit its code.

This file is read in every session, so it holds only the everyday commands and the rules.
Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names; read the whole ROADMAP milestone only when changing its plan.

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
- **Structural Optimization** (`structural-optimization`): Measure before and after with the same inputs.
  Remove work and share results before adding caches.
  Track changes at the data owner so every write is covered, and keep results correct when caches are rebuilt.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build (window + Editor + cooker + headless) + tests; -SkipTests for inner-loop edits
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug -SkipTests

# Pure headless build (no SDL3) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug
```

### Before a Pull Request
```powershell
# PC, before opening or pushing a pull request; CI runs the rest (steps and switches: the script's header)
powershell -ExecutionPolicy Bypass -File scripts/pre_pr_check.ps1
# Once per PC: the WSL distros its Linux steps use
powershell -ExecutionPolicy Bypass -File scripts/setup_wsl_checks.ps1
```

### When CI Fails
A pull request runs clang-format, Mutation, and the build, tests and clang-tidy of Linux `headless-debug` and `headless-release` and of Windows `windows-debug` (`.github/workflows/ci.yml`).
The merge queue, main pushes and the nightly run add Windows `windows-release` and the Linux sanitizers; on a pull request those jobs report success without building (step "Skip build"), so their green check there tested nothing.
Read a failure from the preset's required check (`Windows (<preset>)`, `Linux (<preset>)`): its annotations, log and job summary name each failing test, compiler or clang-tidy error and uncovered changed line of the preset's failed jobs (`scripts/ci/failure_summary.py`).
A cause marked `infrastructure` (a package apt cannot find, a host that cannot be resolved) is the runner's, not the code's: re-run the failed jobs once.
A whole job log: `gh api repos/Plana-Engine/PlanaEngine/actions/jobs/<job id>/logs`.
```powershell
scripts/format.sh --check                                 # clang-format
scripts/pre_pr_check.ps1                                  # clang-tidy jobs: its steps tidy (Windows) and linux-tidy (WSL)
build/<preset>/bin/plana_tests "<test name>"              # a failed test, in a build of the job's preset
scripts/pre_pr_check.ps1 -Linux                           # changed-line coverage (Linux headless-debug build job)
scripts/pre_pr_check.ps1 -Mutation                        # Mutation (changed lines)
cmake --workflow --preset headless-sanitize-thread        # a sanitizer job (Linux; or headless-sanitize-address)
```

### CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset <preset>   # headless-{debug,release,sanitize-address,sanitize-thread}, windows-{debug,release}
scripts/build.sh [preset]            # Linux shortcut; defaults to headless-debug (Linux CI runs every headless-* preset)
scripts/cloud/vcpkg.sh cmake --preset headless-debug   # Claude cloud session: prebuilt vcpkg ports from GitHub Packages (needs PLANA_PACKAGES_TOKEN), not a ~20 min build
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

Everything else (release benchmarks, launcher, real-time recording, look-dev before/after, capture metadata, local scene smoke test, cooker, `plana.exe` headless/golden/MCP/Editor runs, regenerating goldens): [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음).

---

## 2. Module Dependency Rules (Strict DAG)

Engine modules (`engine/<module>` = `plana::<module>`) form a strict DAG listed once in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).
Link a module `PRIVATE` unless your public headers include it, so a module's headers reach only targets that link it or get it through a `PUBLIC` chain (the compiler refuses the rest).
To depend on a new module, link it and add it to that list and the ARCHITECTURE 2.1 table; configure fails when the links, the list and the table disagree.
The ones agents trip over: `render` never depends on `world`/`physics`/`anim`; `asset` and `anim` never on `rhi`/`render`; `runtime` never on `agent`/`editor`; `games/*` link only `gameplay` (their executable also its entry point: `cli_lib`, or `launch` in `PLANA_SHIPPING`), never the reverse.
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
  Rules stay short and sit in the group the section 3 intro names; examples and procedures go in the check's error message; ARCHITECTURE keeps only module boundaries, data flow and cross-module principles, never how a feature works.
  Cite a rule by its slug (AGENTS.md rule `header-isolation`), never a number; to drop a rule, delete it and fix every citation of its slug.
  Research notes go in `docs/research/`: reference only, never the source of a decision.
- **People and Agents Share Editor Commands** (`shared-editor-commands`): Every engine command (world edits, data-file values, run control, captures and replays) is one registered command that both Editor and agents (`plana::agent`/MCP) reach: what an agent can do, a person can do, and the other way round.
  New Editor actions call the agent tools; the current exceptions and the scope cap on hand-built UI are listed in ARCHITECTURE 3.6.
  Checked part: `scene_save` writes only the fields agents changed, `entity_spawn` refuses an existing uuid, tool kinds (query/edit/control) tested.
- **No Singletons for Simulation/Runtime** (`no-singletons`): `Runtime`, `World`, `AssetManager`, `PhysicsWorld`, `EditorSession`, `AgentDispatcher` and `AgentIpcServer` (and the planned `plana::net` objects) are instance-owned; inject ports/IDs through `RuntimeConfig`.
  Only process-global infrastructure (`Logger`, `Assert`, crash handler, `volk`, ref-counted `SDL_Init`) may be global.
  Checked part: two Runtimes stepped side by side end where each ends alone (`tests/runtime/TestTwoRuntimes.cpp`).
- **Tuning, Not Constants; Engine/Game Split** (`tuning-not-constants`): Never hardcode gameplay/physics tuning or balance constants in `.cpp` (where they go: rule `tuning-single-source`).
  `engine/*` stays genre-agnostic and `STATIC`; title rules go in `games/` targets implementing `IGameModule` (`games/* -> engine/*`).
  An engine feature's pull request names where a later Stage in `docs/ROADMAP.md` uses it again; if none, build it in the game first.
  Checked part: dependency direction (`cmake/VerifyModuleDag.cmake`).
- **ECS State Placement** (`ecs-state-placement`): Per-entity data -> component (plain value struct); game-wide state that belongs to no entity -> a game resource (`world::GameResource`, declared in the system's view), never `IGameModule` members; shared balance -> `Tuning` (rule `tuning-single-source`); SDK handles/caches -> private tables of an engine service, keyed by `EntityId`, pruned by query each tick; what other modules read per entity -> the owner's `*RuntimeComponent` (rule `write-owner`), never a subsystem lookup.
  State a later tick reads back lives on the entity (the game's in a field of its own component; large state: a `MarkRuntimeOnly()` component); engine services (`world::EngineService`) hold only caches whose loss never changes results.
  Link entities with `world::EntityRef`, never a bare `EntityId` or a name.
  Why: ARCHITECTURE 3.3.
  Checked part: no game system can reach `IGameModule` members (rule `scheduled-systems`), any `EntityId` (member, container, optional) in a `*Component` struct (`cmake/CheckArchitecture.cmake`), structural changes in `Each` (assert), cache-reset tests (anim, physics).
- **One Axis Convention (Cameras Included)** (`axis-convention`): Right-handed, `+Y` up, meters; every entity (cameras and lights included) faces local `-Z` with local `+X` as its right (Bevy and Godot use the same).
  Code names directions with `core::Axis::Forward` / `Right` / `Up`, `TransformComponent::GetForward()` and the `core::YawForward` family, never with axis literals.
  A rotation in JSON (files, saves, agent tools) is degrees `[pitch, yaw, roll]` about x, y, z (right-hand rule: positive pitch tilts `-Z` up, positive yaw turns it left), applied yaw, then pitch, then roll (`core::QuatFromPitchYawRollDeg`).
  Imported models are turned once by the cooker (rule `source-conventions`); details: ARCHITECTURE 3.3 (Axis Convention).
  Checked part: axis unit tests (`tests/core/TestAxisConvention.cpp`); the scene loader refuses a scene older than schema 5.
- **Names Tools Cannot Pick** (`names`): Type suffixes have fixed meanings: `Config` = given at creation, fixed; `Params` = tuning values (a tuning resource, `tuning_patch`; `Gpu*Params` = shader constants); `Settings` = per-frame values the renderer or debug draw reads; `Description` = resource creation or binary record; `Options` = input of one call or command line; `State` = mutable runtime state; `Info` = read-only query result; `Request` = one-shot command sent with `World::SendRequest`; `Message` = event written with `World::WriteMessage`; `Resource` = game resource (`world::GameResource`); `Item` = one element of a game resource's array (a `UiList` row).
  Undo = reverting person or agent edits (`agent::AgentUndoJournal`; from M21 the planned `UndoStack`; never a bare `Command`), Rewind = moving the simulation back to an earlier tick, Replay = playing recorded input again; ECS structural changes are `world::Commands`.
  Namespaces and directories are `lower_case` and match the CMake target.
  A constructor parameter that would shadow a member takes the `In` prefix (`Skeleton(InSkeleton)`); angular velocities stay `f32`.
  Checked part: case, `Plana`/`plana_` prefixes, abbreviations (`BANNED_ABBREVIATIONS` in `cmake/CheckStyle.cmake`, `scripts/check_python_names.py`), unit suffixes on reflected fields (`tests/core/TestUnitSuffixes.cpp`), `core::Degrees`/`core::Radians` angles, fixed-width integers (`i32`, `u8`, `usize`; clang-tidy `custom-fixed-width-integers`), suffix synonyms (`cmake/CheckArchitecture.cmake`), `-Wshadow`/`-Wconversion`; each failure names the replacement.
- **Names Are StringIds** (`string-ids`): A name that code compares or looks up (input actions, tuning names, animation states, systems, component, request and message types) is a `core::StringId`: `"jump"_id` in code, `core::StringId::FromText` for names read from data.
  A content path kept in a component, request, tuning value or parsed content file (`JsonObjectReader::Read` checks its form) is the `core::AssetPath` of its kind (`core::MeshPath`, `core::PrefabPath`); other paths, log lines and text shown on screen stay `std::string`; a closed set of names the engine knows is an enum.
  Checked part: a `std::string` never converts to a `StringId` or an `AssetPath`, nor a path of one kind to another (compile error); a path read from data names its content root (`core::CheckAssetPathForm`).
- **Local-Only Content** (`local-only-content`): Assets whose license forbids redistribution and everything derived from them live only in gitignored paths (`content/local/<kind>/<asset>/`, `content/cooked/`, `build/`, `downloads/`, `scratch/`); never commit, upload or reference them from committed files.
  Each asset folder keeps the source readme and license.
  Tests and scripts that need them `SKIP` when missing; `scripts/smoke_scenes.ps1` opens local scenes after every Windows build (ARCHITECTURE 4.1).
  Checked part: CTest `plana_local_content_check` (committed data referencing `local/`).
- **Workflow** (`workflow`): Every change is a pull request against `main`, opened ready for review; the merge queue tests it on top of `main` and merges it, so leave nothing for a human to merge.
  Open a draft only while it is unfinished or must not merge before another pull request; a change that needs another open pull request is stacked on that one's branch (steps: `scripts/check_pr_stack.py`).
  On a PC, run `scripts/pre_pr_check.ps1` from the change's worktree before opening or pushing; a pull request dropped from the queue failed there: read the failing job, fix, and push.
  Worktrees go in `../PlanaEngine.worktrees/<name>/`, outputs (captures, images, logs) in `scratch/`, and `build/` holds builds only; delete leftovers (`scripts/clean_build.py` lists them; the session-start hooks of `.claude`, `.codex` and `.gemini`, kept identical, remove finished worktrees), never hide them with `.gitignore`.
  On a PC, run git from the repository root in the forms `.claude/settings.json` pre-allows, not `git -C <path>`.
  A pull request fixing an earlier one's bug adds `Fixes-regression-from: #N` to its description (`scripts/ci/quality_trend.py`); a pure reformatting commit goes in `.git-blame-ignore-revs`.
  Reports say which claims were measured and which are guesses, and compare runs only with the same inputs (build, scene, content).
  Checked part: stacks and conflicts with open pull requests (`scripts/pre_pr_check.ps1`); piled-up leftovers (`scripts/clean_build.py --warn`).

### 3.2 Checked: Know These Before Designing

- **Multiplayer-Ready Basics** (`multiplayer-ready`): Keep the three principles of ARCHITECTURE 3.5: simulation state changes only in fixed-tick systems, anything stored or sent outside the process names entities by `Uuid`, gameplay reads input only as named actions.
  Game code gets time, randomness and physics only from its view (`world::FixedTime`, `MakeTickRandom`, `gameplay::GamePhysics`).
  **Checked:** `cmake/CheckArchitecture.cmake` and clang-tidy `custom-game-*` on `games/*`, agent RPCs refuse `entity_id`, assert on undefined input names.
- **Tick Rate Is a Setting** (`tick-rate-from-time`): The fixed tick rate is each game's `fixed_tick_hz` (`core::DefaultFixedTickHz` without a game), so code reads the step from `world::FixedTime` and states limits per second, never per tick; a rate that stays 60 whatever the tick (a clip probe, a reference rate of tuning values) is a named `...Hz` constant.
  **Checked:** a literal `/ 60` or `* 60` in engine, tools and games code (`cmake/CheckArchitecture.cmake`).
- **All Per-Tick Logic Is a Scheduled System** (`scheduled-systems`): Engine and game logic run only as named systems on `world::SystemScheduler` (`<module>.<system>`, games `<project_name>.<system>`), each a free function taking one view that declares what it touches (`world::SystemWorld<Reads, Writes, Sends, Takes>`, a game's `gameplay::GameWorld`); never calls added to `Runtime::StepFrame`.
  Engine modules give their systems a stage only and the runtime's stage table orders them; games order theirs with `After`/`Before`.
  Details: ARCHITECTURE 3.3 (`SystemScheduler`).
  **Checked:** the compiler (the view; a game system is a function pointer, so a capturing lambda does not compile), `GameSystemRegistrar`.
- **Engine State Has One Writer** (`write-owner`): What an engine system computes lives only in its owner module's `*RuntimeComponent` (`using RuntimeOf = ...;`, a world-space result `Global*`), written only with that module's `WriteKey`; other modules read it and command it with a request.
  `Transform` has one owner per entity (physics for what it moves, others send `physics::TeleportRequest`; otherwise the one module that moves it), and a camera's `Projection` and `Camera` belong to whoever drives it; components without a write key are the game's alone.
  **Checked:** the compiler (`WriteKey`, views), `World::RegisterComponent`, `cmake/CheckArchitecture.cmake`, `tests/runtime/TestWriteOwnerAudit.cpp`.
- **Header Isolation** (`header-isolation`): Public headers (`engine/*/include/**`, `tools/*/include/**`) include no OS/SDK/third-party headers; keep them in `.cpp` files behind PIMPL or opaque handles.
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Vulkan Stays in `engine/rhi/src`** (`vulkan-in-rhi`): Only `engine/rhi/src/` includes, names or links Vulkan/volk/VMA; everything else speaks `rhi::` types (add a neutral `rhi::` type or call, or a `DeviceProperties::Supports*` flag when other APIs lack it).
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Headless Builds** (`headless-builds`): Every subsystem compiles and passes tests with both `PLANA_HEADLESS_ONLY=ON` and `OFF`.
  **Checked:** CI builds and tests `headless-*` and `windows-*` presets.
- **No Exceptions** (`exception-boundary`): Code in `engine/`, `tools/` and `games/` is built without C++ exceptions (test programs alone turn them on, for Catch2): a call that can fail for more than one reason returns `core::Result<T>` (a failure is made only with `core::Fail`), a lookup with one way to fail returns `bool`, `std::optional` or `nullptr`; a standard-library or third-party throw ends the process through the crash handler; JSON is `core::Json`.
  Details: ARCHITECTURE 3.1.
  **Checked:** the compiler (`throw`/`try` do not compile), `cmake/CheckArchitecture.cmake` (`OutError` parameters, nlohmann/json outside `engine/core/src`).
- **Interface-Only Inheritance** (`interface-only-inheritance`): Components and gameplay data are plain structs; derive only from `I*` interfaces (virtual functions only, no data), make every derived type `final`; third-party bases (`JPH::`, `Catch::`) only in `src/`/`tests/` adapters.
  **Checked:** `cmake/CheckArchitecture.cmake`.
- **Tuning Values Have One Source** (`tuning-single-source`): A value the whole game shares is one world tuning resource (`world::TuningResource`) that systems only read, and code holds its default values; an optional `config/<name>.json` holds only the fields that differ from them (`world::SaveTuningFile` writes just those).
  Values that differ per kind of entity are component fields, kept in its prefab, never a tuning domain or a named profile.
  Details: ARCHITECTURE 3.3 (`world::TuningResource`).
  **Checked:** CTest static config audit (`tests/world/TestWorldEcsAndScene.cpp`: a config file loads and repeats no default).
- **JSON Keys Come From C++ Names** (`json-keys-from-names`): A reflected field is registered as `.Field("Member", &Type::Member)` (`"Outer.Inner"` when nested) and its snake_case JSON key (`chassis_mass_kg`) is derived, the only spelling files, patches and agents accept; hand-written JSON (`*.animgraph.json`) uses snake_case keys too, and renaming or removing a field adds its old key to `scripts/migrate_scenes.py`.
  Enum values are written as the enumerator name (`"LitPbr"`, `core::EnumName`), never integers or an `XToString` switch.
  A data file leaves out a field whose value is its default (the engine's scene and prefab writer drops them itself; hand-written files such as `*.particle.json` follow the same rule).
  **Checked:** `core::JsonKeyFromCppName`, name = member in `cmake/CheckArchitecture.cmake`.
  **Unchecked:** hand-written JSON (keys and left-out defaults), old keys in the migrator.
- **Foreign Conventions in One File** (`source-conventions`): Axis, handedness and unit conversions from MMD (PMX/VMD), Unity (VRM 0.x) and the turn of +Z-facing glTF to the engine's -Z live only in `tools/cooker/include/plana/cooker/SourceConventions.h`; the cooker calls its `conventions::` functions, each with a known-answer case in `tests/cooker/TestSourceConventions.cpp`.
  **Checked:** `cmake/CheckArchitecture.cmake`, known answers (C++ and `tests/scripts/test_pmx_converter.py`).
  **Unchecked:** Python converters.
- **Game Projects & Content Roots** (`game-projects`): A game or sample is `games/<name>/` with `plana_project.json` and a CMakeLists.txt calling `plana_add_game_project()`, never edits to engine, top-level CMake or launcher files; content paths and cooked asset keys start with `engine://` or `game://`, and a scene that needs game rules lives in that game's `content/scenes/`.
  Details: ARCHITECTURE 3.5 (game project descriptor, `required_game_module`), 3.6 (VFS).
  **Checked:** `cmake/PlanaGameProject.cmake`, CTest `plana_content_paths_check`.
- **Tests With Every Change** (`tests-with-every-change`): Every feature or bugfix adds Catch2 tests in `tests/<module>/`, named like the engine or tools module it tests (a game's in `tests/games/<name>/`; shared helpers only in `tests/support/`); a test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)`, never `SUCCEED`/`WARN` + `return`.
  A green CI run is the reference result.
  **Checked:** GPU-unavailable tests fail on CI; temp paths in tests (`cmake/CheckArchitecture.cmake`); changed-line coverage (`scripts/ci/coverage.sh`) and mutation score (`scripts/ci/mutation_changed_lines.py`) on Linux CI.
  **Unchecked:** whether the tests check the right results.

### 3.3 Left to the Style Tools

Run `scripts/format.ps1` before committing; CI runs the rest.
These rules live in their checks, and each failure names the rule and how to fix it: `mechanical-formatting` (`scripts/format.sh --check`, CTest `plana_coding_style_check`), `auto-when-obvious` (clang-tidy `custom-explicit-numeric-type`), `no-milestone-labels` (`cmake/CheckArchitecture.cmake`), `enum-switch-no-default` (clang-tidy `custom-enum-switch-default`), `doc-paths-exist` (CTest `plana_doc_paths_check`), `function-size` (clang-tidy `readability-function-size`, marker count in `cmake/CheckArchitecture.cmake`).
