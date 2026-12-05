# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is a C++20 game engine (CMake + Ninja, vcpkg manifest mode, SDL3, Vulkan 1.3, VMA, Slang) targeting realistic PBR and NPR/Toon visuals. Only AI agents edit its code.

This file is read in every session, so it holds only the everyday commands and the rules. Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) only at the section a rule or task names; read the whole ROADMAP milestone only when changing its plan.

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

### Machines That Cannot Build (Cloud Sessions)
```bash
scripts/quick_check.sh   # run before pushing: format + clang-tidy (custom checks too) on files changed vs origin/main; installs pinned tools on first run
```

### CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset <preset>   # headless-{debug,release}, windows-{debug,release}, linux-{debug,release}
scripts/build.sh [preset]            # Linux shortcut; defaults to headless-debug (Linux CI runs headless-{debug,release})
```

### Formatting (clang-format 22.1.3, enforced in CI and by CTest `plana_coding_style_check`)
Install: Visual Studio "C++ Clang tools for Windows" component (bundles 22.1.3) or `pip install clang-format==22.1.3`. Other major versions format differently: the CTest check skips the format part with a warning, and the scripts warn.
```bash
scripts/format.sh            # format all tracked C++ files and canonical JSON data files in place (Windows: scripts/format.ps1)
scripts/format.sh --check    # CI gate; exits non-zero on any unformatted file
```

### Run Specific Catch2 Tests
```powershell
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"   # ECS/schema/content static guardrails
.\build\windows-debug\bin\plana_tests.exe --list-tags      # every subsystem/milestone tag, e.g. "[render][toon][m6]"
```

Everything else (release benchmarks, launcher, real-time recording, look-dev before/after, capture metadata, local scene smoke test, cooker, `plana.exe` headless/golden/MCP/DevTools runs, regenerating goldens): [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음).

---

## 2. Module Dependency Rules (Strict DAG)

Engine modules (`engine/<module>` = `plana::<module>`) form a strict DAG listed once in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake). Link a module `PRIVATE` unless your public headers include it, so a module's headers reach only targets that link it or get it through a `PUBLIC` chain (the compiler refuses the rest). To depend on a new module, link it and add it to that list and the ARCHITECTURE 2.1 table; configure fails when the links, the list and the table disagree. The ones agents trip over: `render` never depends on `world`/`physics`/`anim`; `asset` and `anim` never on `rhi`/`render`; `runtime` never on `agent`/`devtools`; `games/*` depend only on `runtime` and `gameplay` (their executable on `cli_lib`), never the reverse. Full table with what each module holds: [ARCHITECTURE 2.1](docs/ARCHITECTURE.md#21-모듈-의존성-표).

---

## 3. Coding & Architecture Guardrails

Each rule ends with **Checked:** (a build check, test, assert or API that fails when it is broken) or **Unchecked** (only review catches it). Details live at the ARCHITECTURE section the rule names; how rules are written, cited and dropped: `single-source-of-truth`.

- **Names** (`names`): `PascalCase` for every identifier and `.h`/`.cpp` file; namespaces and directories `lower_case` matching the CMake target; macros `PLANA_*`; no `Plana`/`plana_` or Hungarian prefixes. Spell words out (`Index`, `Previous`, `Position`, not `Idx`, `Prev`, `Pos`); only common short forms (`Min`, `Max`, `Id`, ...; full list: ARCHITECTURE 6 `names`) and unit suffixes stay. A reflected float or vector field ends in its unit (`M`, `Sec`, `Deg`, ...) and angles use `core::Degrees`/`core::Radians`. Type suffixes `Config`, `Params`, `Settings`, `Description`, `Options`, `State`, `Info` have fixed meanings (ARCHITECTURE 6 `names`). **Checked:** clang-tidy naming, `cmake/CheckStyle.cmake` (C++ and Slang), `cmake/CheckArchitecture.cmake`, `tests/TestUnitSuffixes.cpp`, angle types; each failure names the replacement. **Unchecked:** picking the suffix that matches the meaning.
- **Header Isolation** (`header-isolation`): Public headers (`engine/*/include/**`, `tools/*/include/**`) include no OS/SDK/third-party headers; keep them in `.cpp` files behind PIMPL or opaque handles. **Checked:** `cmake/CheckArchitecture.cmake` (full banned list).
- **Headless Builds** (`headless-builds`): Every subsystem compiles and passes tests with both `PLANA_HEADLESS_ONLY=ON` and `OFF`. **Checked:** CI builds and tests `headless-*` and `windows-*` presets.
- **`Inspect()` & Clean Protocol Streams** (`inspect-and-clean-streams`): Major subsystems expose `nlohmann::json Inspect() const` for the CLI and `plana::agent`. When JSON or MCP owns `stdout` (`--mcp`, `--inspect`, `--rpc`), call `core::Logger::SetConsoleEnabled(false)` before subsystem init. **Unchecked.**
- **Tuning, Not Constants; Engine/Game Split** (`tuning-not-constants`): Never hardcode gameplay/physics tuning or balance constants in `.cpp`; expose them as `Tuning` JSON (terms `RuntimeConfig` / `Tuning` / `Hot Reload`: ARCHITECTURE 1). `engine/*` stays genre-agnostic and `STATIC`; title rules go in `games/` targets implementing `IGameModule` (`games/* -> engine/*`). **Checked:** dependency direction (`cmake/VerifyModuleDag.cmake`). **Unchecked:** the rest.
- **No Singletons for Simulation/Runtime** (`no-singletons`): `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `DevToolsSession` and `Agent` are instance-owned; inject ports/IDs through `RuntimeConfig`. Only process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) may be global. Why: ARCHITECTURE 3.5 (`plana::runtime`). **Unchecked.**
- **Tests With Every Change** (`tests-with-every-change`): Every feature or bugfix adds Catch2 tests in `tests/`. A test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)`, never `SUCCEED`/`WARN` + `return`. A green CI run is the reference result (ARCHITECTURE 6 `tests-with-every-change`). **Checked:** warnings-as-errors, clang-tidy, clang-format and `cmake/Check*.cmake` in build/CTest/CI; GPU-unavailable tests fail on CI. **Unchecked:** whether a change has tests.
- **DevTools Views, Agents Edit** (`devtools-view-agents-edit`): DevTools views and tweaks the live world only within its Scope Cap (reflected Inspector, `Tuning` sliders, diagnostics, viewport picking and transform gizmo); never add entity/component create or delete UI or level/graph authoring tools. Creating, deleting and restructuring entities goes through agents (`plana::agent`/MCP); Blender authors assets only, never scenes. Saving writes only authored changes, never live or simulated state; agents save only when asked or at the end of a headless batch job. Details: ARCHITECTURE 3.6 (Scope Cap, Pending Changes). **Checked:** `scene.save` writes only the fields agents changed, `entity.spawn` refuses an existing uuid, tool kinds (query/edit/control) tested. **Unchecked:** the rest.
- **ECS State Placement** (`ecs-state-placement`): Per-entity data -> component (plain value struct); shared balance -> `Tuning`; SDK handles/caches -> private subsystem tables. State a later tick reads back lives on the entity (small: `Inspectable` telemetry field; large: `MarkRuntimeOnly()` component); tables hold only caches whose loss never changes results. Link entities with `world::EntityRef`, never a bare `EntityId` or a name. Details and `FieldFlags`: ARCHITECTURE 6 `ecs-state-placement`. **Checked:** any `EntityId` (member, container, optional) in a `*Component` struct (`cmake/CheckArchitecture.cmake`), structural changes in `EachDeterministic` (assert), cache-reset tests (anim, physics). **Unchecked:** the rest.
- **Single Source of Truth** (`single-source-of-truth`): Update `docs/ARCHITECTURE.md` and `docs/ROADMAP.md` in the same change when boundaries or milestone plans change. Keep each rule here to 1-3 lines plus its check; reasons, examples and procedures go in code comments or ARCHITECTURE (section 6 under the rule's slug), never in both. Cite a rule by its slug (AGENTS.md rule `header-isolation`), never a number; to drop a rule, delete it and fix every citation of its slug. Research notes go in `docs/research/`: reference only, never the source of a decision. **Unchecked.**
- **Formatting Is Mechanical** (`mechanical-formatting`): Run `scripts/format.sh` before committing; never hand-format C++, Python or JSON data (it runs clang-format, `scripts/format_json.py` and ruff). `.slang` has no formatter: wrap its lines by hand at 120 columns. C++ writes JSON with `core::ToCanonicalJsonText` (never `dump(2)`). Pure reformatting commits go in `.git-blame-ignore-revs`. **Checked:** `format.sh --check` in CI, CTest `plana_coding_style_check` (also Slang line length).
- **Local-Only Content** (`local-only-content`): Assets whose license forbids redistribution and everything derived from them live only in gitignored paths (`content/local/<kind>/<asset>/`, `content/cooked/`, `build/`, `downloads/`, `scratch/`); never commit, upload or reference them from committed files. Tests and scripts that need them `SKIP` when missing. Details: ARCHITECTURE 6 `local-only-content`. **Checked:** CTest `plana_local_content_check` (committed data referencing `local/`). **Unchecked:** the rest.
- **Game Projects & Content Roots** (`game-projects`): A game or sample is `games/<name>/` with `plana_project.json` and a CMakeLists.txt calling `plana_add_game_project()`; never edit engine, top-level CMake or launcher files to add one. Content paths start with `engine://` or `game://`. Details: ARCHITECTURE 6 `game-projects`. **Checked:** `cmake/PlanaGameProject.cmake`, CTest `plana_content_paths_check`.
- **`auto` Only When the Type Is Obvious** (`auto-when-obvious`): Use `auto` only when the right-hand side spells the type, and for iterators, lambdas and structured bindings; always spell numeric/math types. **Checked:** clang-tidy `custom-explicit-numeric-type`.
- **One Axis Convention (Cameras Included)** (`axis-convention`): Right-handed, `+Y` up, meters; every entity (cameras and spot lights included) faces local `+Z` with local `-X` as its right. Only the renderer's view matrix flips to `-Z`; never add a `-Z` forward elsewhere. Details: ARCHITECTURE 3.3 (Axis Convention). **Checked:** old camera scenes fail to load until migrated. **Unchecked:** new code.
- **Interface-Only Inheritance** (`interface-only-inheritance`): Components and gameplay data are plain structs. Derive only from `I*` interfaces (virtual functions only, no data); every derived type is `final`; keep the base clause on the declaration line. Third-party base exception: ARCHITECTURE 6 `interface-only-inheritance`. **Checked:** `cmake/CheckArchitecture.cmake`.
- **All Per-Tick Logic Is a Scheduled System** (`scheduled-systems`): Engine and game logic run only as named systems on `world::SystemScheduler`, never as calls added to `Runtime::StepFrame`. Name them `<module>.<system>` (games: `<project_name>.<system>`), order only with `After`/`Before`, and declare every touched component in `Reads`/`Writes` by reflection name (`"Transform"`). `Runtime::RegisterStageCallback` is only for tools and tests that observe frames. Details: ARCHITECTURE 3.3 (`SystemScheduler`), 6 `scheduled-systems`. **Checked:** `GameSystemRegistrar` (fixed-tick stages, name prefix), access check in assert builds + all-scenes test. **Unchecked:** field writes through `TryGet` pointers.
- **Workflow** (`workflow`): Open every change as a pull request against `main`; it merges automatically once CI passes, so leave nothing for a human to merge. Run full builds and suites by pushing and reading CI; locally run only what the change touches. `build/` holds builds only (preset build dirs, worktrees); outputs (captures, comparison images, videos, logs, temporary files) go to `scratch/` at the repository root, which may be emptied at any time. Worktrees are deleted (`git worktree remove`) once their change merges or is dropped; never hide leftovers with `.gitignore`. Reports say which claims were measured and which are guesses, and runs are compared only with the same inputs (build, scene, content). `scripts/clean_build.py` lists leftovers under `build/` and `scratch/` (it never deletes; remove them by hand after checking the list). Details: ARCHITECTURE 6 (`workflow`). **Checked:** `scripts/clean_build.py --warn` (launcher header, end of `scripts/quick_check.sh`) warns when finished worktrees or 5 GB of leftovers pile up.
- **Multiplayer-Ready Basics** (`multiplayer-ready`): Keep the three principles of ARCHITECTURE 3.5 (`plana::net`): state changes only in fixed-tick systems; anything stored or sent outside the process names entities by `Uuid`; gameplay reads input only as named actions/axes from `InputFrame`. Game code gets no clock, threads, files, environment, unseeded random or mutable global state: use `GameStepInfo`, `gameplay::MakeTickRandom` and `gameplay::GamePhysics`. **Checked:** `cmake/CheckArchitecture.cmake` and clang-tidy `custom-game-*` on `games/*`, `GamePhysics` surface, agent RPCs refuse `entity_id`, assert on undefined input names.
- **Vulkan Stays in `engine/rhi/src`** (`vulkan-in-rhi`): Only `engine/rhi/src/` includes, names or links Vulkan/volk/VMA (`vk*`, `Vk*`, `VK_*`, `Vma*`, `SDL_Vulkan_*`); everything else speaks `rhi::` types. Need something Vulkan-only? Add a neutral `rhi::` type or call. Details: ARCHITECTURE 6 `vulkan-in-rhi`. **Checked:** `cmake/CheckArchitecture.cmake`.
- **Tuning Values Have One Source** (`tuning-single-source`): Code holds only a tuning domain's default values; named profiles live only in its JSON under `content/config/`, whose default profile equals the struct defaults (change both in one commit). Details: ARCHITECTURE 6 `tuning-single-source`. **Checked:** CTest static config audit.
- **JSON Keys Come From C++ Names** (`json-keys-from-names`): A reflected field is registered as `.Field("Member", &Type::Member)` (`"Outer.Inner"` for a nested member); its JSON key is always derived as snake_case (`chassis_mass_kg`, `ramp_skin_shadow_tint`) and is the only spelling files, patches and agents accept. Hand-written JSON (SpringBone, surfaces, input, animgraph) uses snake_case keys too. Renaming or removing a field adds its old key to `scripts/migrate_scenes.py`. Details: ARCHITECTURE 6 `json-keys-from-names`. **Checked:** `core::JsonKeyFromCppName` (no separate key argument), name = member in `cmake/CheckArchitecture.cmake`. **Unchecked:** hand-written JSON, old keys in the migrator.
- **Foreign Conventions in One File** (`source-conventions`): Axis, handedness and unit conversions from MMD (PMX/VMD), Unity (VRM 0.x) and -Z-facing glTF live only in `tools/cooker/include/plana/cooker/SourceConventions.h`; the cooker calls its `conventions::` functions instead of flipping signs inline. A new conversion gets a known-answer case in `tests/TestSourceConventions.cpp`. Details: ARCHITECTURE 6 `source-conventions`. **Checked:** sign flips and bare `MmdUnitToMeters` elsewhere in `tools/cooker` (`cmake/CheckArchitecture.cmake`), known answers (C++ and `tests/scripts/test_pmx_converter.py`). **Unchecked:** Python converters.
- **No Milestone Labels in Code** (`no-milestone-labels`): Comments and strings under `engine/`, `tools/` and `games/` name the behavior, not the milestone that added it (no `M7 path`); write "planned" for unbuilt work. Details: ARCHITECTURE 6 `no-milestone-labels`. **Checked:** `cmake/CheckArchitecture.cmake`.
- **Paths in Documents Exist** (`doc-paths-exist`): Every repository path a Markdown document names exists; fix the documents in the same change that renames or deletes a file. **Checked:** CTest `plana_doc_paths_check`.
- **Functions Stay Under 200 Lines** (`function-size`): Split a function past 200 lines into named steps; never add a `NOLINTNEXTLINE(readability-function-size)` marker (older markers may only decrease). Details: ARCHITECTURE 6 `function-size`. **Checked:** clang-tidy `readability-function-size`, marker count in `cmake/CheckArchitecture.cmake`.
