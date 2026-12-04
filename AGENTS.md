# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is a C++20 game engine (CMake + Ninja, vcpkg manifest mode, SDL3, Vulkan 1.3, VMA, Slang) targeting realistic PBR and NPR/Toon visuals. Only AI agents edit its code.

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) before making architectural changes.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build (window + DevTools + cooker + headless) + tests; -SkipTests for inner-loop edits
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug -SkipTests

# Pure headless build (no SDL3 / ImGui) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Release build + 1080p >= 60 FPS gates (M3 PBR/CSM/IBL, M6 Toon/SpringBone/post-process)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m3.ps1
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m6.ps1

# Launcher (AI agents: pass -NonInteractive) and opening a registered game/sample project in a window
.\run_plana.bat -NonInteractive
powershell -ExecutionPolicy Bypass -File scripts/launcher.ps1 -Action game:vehicle_sandbox

# Real-time window recording with system audio -> build/video/<scene>_realtime.mp4 + .json (recorder drops vs engine hitches; needs ffmpeg, e.g. ShareX's)
powershell -ExecutionPolicy Bypass -File scripts/record_realtime.ps1 -Scene m8_stage_timeline

# Look-dev before/after: capture every lighting preset x shot, then build a compare page (docs/LOOKDEV.md)
python scripts/lookdev_capture.py --label before   # ... change + rebuild ...   --label after
python scripts/lookdev_compare.py --before build/lookdev/before --after build/lookdev/after

# Reproduction info inside any engine PNG (PrtScr in a window, render.capture, --capture); the agent tool capture_restore puts that view back (ARCHITECTURE 3.6, Capture Metadata)
python scripts/capture_info.py build/captures/screenshot_<time>.png

# Headless-load every gitignored content/local scene (CI never sees them; -All adds committed scenes, -Render uses the GPU)
powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1
```

### Machines That Cannot Build (Cloud Sessions)
```bash
scripts/quick_check.sh   # format + clang-tidy (custom checks too) on files changed vs origin/main; installs pinned tools on first run
```

### CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset <preset>   # headless-{debug,release}, windows-{debug,release}, linux-{debug,release}
scripts/build.sh [preset]            # Linux shortcut; defaults to headless-debug (Linux CI runs headless-{debug,release})
```

### Run Cooker, CLI, MCP & DevTools Directly
```powershell
# Cook glTF 2.0 / VRM (.gltf/.glb/.vrm) into .passet + .avatar.json + asset_manifest.json (other content/models/* the same way).
# A `<model>.cook.json` sidecar assigns Toon part roles + FaceSdf/Ramp/MatCap textures (toon_test_kit; sources from scripts/build_m6_toon_kit.py).
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix pbr_test_kit --json

# Headless inspect, golden diff (CTest already runs every golden via Catch2 "[golden]"), MCP stdio, DevTools
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene engine://scenes/lookdev_day.scene.json --frames 8 --width 320 --height 240 --golden tests/golden/lookdev_day_full_320x240.png --diff-out build/diff.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --devtools --scene engine://scenes/m5_humanoid_showcase.scene.json --agent-port 19777
.\build\windows-debug\bin\plana_devtools.exe --content-root content --scene engine://scenes/m5_humanoid_showcase.scene.json
```
`plana.exe` with no arguments at all (double-click) opens an empty scene in a maximized window (`--window --maximized --scene empty`); with any argument it keeps the headless single-frame default, so scripts must pass their flags explicitly.
Regenerate a golden with `--capture tests/golden/<name>.png` (same flags, no `--golden`) only when the visual change is intended, and say why in the commit. Goldens taken inside a test at a timeline time (M8 stage, `[golden][m8]`) are saved by the test itself when the PNG is missing and `PLANA_CAPTURE_GOLDENS=1` is set; without it they skip. All flags: `plana.exe --help`.

### Formatting (clang-format 22.1.3, enforced in CI and by CTest `plana_coding_style_check`)
Install: Visual Studio "C++ Clang tools for Windows" component (bundles 22.1.3) or `pip install clang-format==22.1.3`. Other major versions format differently: the CTest check skips the format part with a warning, and the scripts warn.
```bash
scripts/format.sh            # format all tracked C++ files and canonical JSON data files in place (Windows: scripts/format.ps1)
scripts/format.sh --check    # CI gate; exits non-zero on any unformatted file
git config core.hooksPath .githooks   # optional: pre-commit check of staged C++ files
```

### Run Specific Catch2 Tests
```powershell
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"   # ECS/schema/content static guardrails
.\build\windows-debug\bin\plana_tests.exe --list-tags      # every subsystem/milestone tag, e.g. "[render][toon][m6]"
```

---

## 2. Module Dependency Rules (Strict DAG)

Allowed engine module dependencies are statically enforced at CMake configure time by [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake):

| Target | Path | Allowed Engine Dependencies | Holds |
| --- | --- | --- | --- |
| `plana::core` | `engine/core` | *(none)* | Memory, jobs, `WorldPos64`, `Uuid`, reflection |
| `plana::platform` | `engine/platform` | `core` | Input, VFS, file watching, optional SDL3 |
| `plana::asset` | `engine/asset` | `core`, `platform` | CPU-only async asset loading (no `rhi`) |
| `plana::rhi` | `engine/rhi` | `core`, `platform` | Thin Vulkan 1.3 + VMA + Slang |
| `plana::render` | `engine/render` | `core`, `asset`, `rhi` | RenderGraph, bindless PBR/Toon (no `world`/`physics`/`anim`) |
| `plana::world` | `engine/world` | `core`, `platform` | ECS `World` + resources, `SystemScheduler`, scenes, `Tuning` |
| `plana::physics` | `engine/physics` | `core`, `asset`, `world` | Jolt, double precision |
| `plana::anim` | `engine/anim` | `core`, `asset`, `world` | CPU-only humanoid anim/IK, `SpringBone` (no `rhi`/`render`/`physics`) |
| `plana::audio` | `engine/audio` | `core`, `platform`, `asset` | miniaudio (PIMPL) music streams, offline mixing, sample clock (no sound card in Headless) |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `world`, `physics` *(+ `ai` once M10 lands)* | `IGameModule` boundary for `games/*` |
| `plana::runtime` | `engine/runtime` | every engine module above except `rhi` *(+ `ui`, `ai`, `net` once they land)* | Composition root, engine systems (no `agent`/`devtools`) |
| `plana::agent` | `engine/agent` | `runtime` | JSON-RPC, TCP IPC, MCP bridge |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF/VRM -> `.passet` + `.avatar.json`, WAV/FLAC/MP3/OGG -> `.paudio` (Raw Opus) |
| `plana::devtools` | `tools/devtools` | `runtime`, `render`, `agent` | Dear ImGui DevTools (`!PLANA_HEADLESS_ONLY`) |
| `plana::cli_lib` | `tools/cli` | `runtime`, `agent`, `[devtools]` | `plana` CLI, headless runner, MCP host |
| `plana::games::vehicle_sandbox` | `games/vehicle_sandbox` | `runtime`, `gameplay`, `cli_lib` | Vehicle sample (`VehicleSandboxModule`); executable from `plana_project.json` |
| `plana::games::third_person_sample` | `games/third_person_sample` | `runtime`, `gameplay`, `cli_lib` | Third-person course sample (`ThirdPersonSampleModule`); executable from `plana_project.json` |

*Content-layer projects (`games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake)). Scheduled M9–M16 targets (`plana::ui`, `plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).*

---

## 3. Coding & Architecture Guardrails

Rules have no numbers: code, docs and check messages cite a rule by its slug, e.g. AGENTS.md rule `header-isolation`. To drop a rule, delete it and update what cites its slug; leave no placeholder. Each rule ends with **Checked:** (a build check, test, assert or API that fails when the rule is broken) or **Unchecked** (only review catches it). Details live in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) at the section named; section 6 has a subsection per rule, headed with the rule's slug.

- **Naming** (`naming`): `PascalCase` for every identifier and `.h`/`.cpp` file name; namespaces and directories `lower_case`, matching the CMake target (`plana::core` in `engine/core/include/plana/core/`); macros `PLANA_*`. No `Plana`/`plana_` or Hungarian (`F`, `E`, `b`) prefixes. **Checked:** clang-tidy `readability-identifier-naming`, `cmake/CheckStyle.cmake` (file names), `cmake/CheckArchitecture.cmake` (prefixes).
- **Header Isolation** (`header-isolation`): Public headers (`engine/*/include/**`, `tools/*/include/**`) never include OS/SDK/third-party headers (Windows, sockets, SDL3, Vulkan, ImGui, fastgltf, stb, Tracy, ...); keep them in `.cpp` files behind PIMPL or opaque handles. **Checked:** `cmake/CheckArchitecture.cmake` (full banned list).
- **Headless Builds** (`headless-builds`): Every subsystem compiles and passes tests with both `PLANA_HEADLESS_ONLY=ON` and `OFF`. **Checked:** CI builds and tests `headless-*` and `windows-*` presets.
- **`Inspect()` & Clean Protocol Streams** (`inspect-and-clean-streams`): Major subsystems expose `nlohmann::json Inspect() const` for the CLI and `plana::agent`. When JSON or MCP owns `stdout` (`--mcp`, `--inspect`, `--rpc`), call `core::Logger::SetConsoleEnabled(false)` before subsystem init. **Unchecked.**
- **Tuning, Not Constants; Engine/Game Split** (`tuning-not-constants`): Never hardcode gameplay/physics tuning or balance constants in `.cpp`; expose them as `Tuning` JSON (terms `RuntimeConfig` / `Tuning` / `Hot Reload`: ARCHITECTURE 1). `engine/*` stays genre-agnostic and `STATIC`; title rules go in `games/` targets implementing `IGameModule` (`games/* -> engine/*`). **Checked:** dependency direction (`cmake/VerifyModuleDag.cmake`). **Unchecked:** the rest.
- **No Singletons for Simulation/Runtime** (`no-singletons`): `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `DevToolsSession` and `Agent` are instance-owned; inject ports/IDs through `RuntimeConfig`. Only process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) may be global. Why: ARCHITECTURE 3.5 (`plana::runtime`). **Unchecked.**
- **Tests With Every Change** (`tests-with-every-change`): Every feature or bugfix adds Catch2 tests in `tests/`. A test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)`, never `SUCCEED`/`WARN` + `return`. A green CI run is the reference result (ARCHITECTURE 6 `tests-with-every-change`). **Checked:** warnings-as-errors, clang-tidy, clang-format and `cmake/Check*.cmake` in build/CTest/CI; GPU-unavailable tests fail on CI. **Unchecked:** whether a change has tests.
- **DevTools Views, Agents Edit** (`devtools-view-agents-edit`): DevTools only views and tweaks live state; never add authoring UI. World edits go through agents (`plana::agent`/MCP); Blender authors assets only, never scenes. Saving writes only authored changes, never live or simulated state; agents save only when asked or at the end of a headless batch job. Details: ARCHITECTURE 3.6 (Scope Cap, Pending Changes). **Checked:** `scene.save` writes only the fields agents changed, `entity.spawn` refuses an existing uuid, tool kinds (query/edit/control) tested. **Unchecked:** the rest.
- **ECS State Placement** (`ecs-state-placement`): Per-entity data -> component (plain value struct); shared balance -> `Tuning`; SDK handles/caches -> private subsystem tables. State a later tick reads back lives on the entity (small: `Inspectable` telemetry field; large: `MarkRuntimeOnly()` component); tables hold only caches whose loss never changes results. Link entities with `world::EntityRef`, never a bare `EntityId` or a name. Details and `FieldFlags`: ARCHITECTURE 6 `ecs-state-placement`. **Checked:** any `EntityId` (member, container, optional) in a `*Component` struct (`cmake/CheckArchitecture.cmake`), structural changes in `EachDeterministic` (assert), cache-reset tests (anim, physics). **Unchecked:** the rest.
- **Single Source of Truth** (`single-source-of-truth`): Update `docs/ARCHITECTURE.md` and `docs/ROADMAP.md` in the same change when boundaries or milestone plans change. Keep each rule here to 1-3 lines plus its check; reasons, examples and procedures go in code comments or ARCHITECTURE (section 6 under the rule's slug), never in both. Research notes go in `docs/research/`: reference only, never the source of a decision. **Unchecked.**
- **Formatting Is Mechanical** (`mechanical-formatting`): Run `scripts/format.sh` (Windows: `scripts/format.ps1`) before committing; never hand-format code or JSON data. C++ writes JSON with `core::ToCanonicalJsonText` (never `dump(2)`), Python with `scripts/format_json.py`. Pure reformatting commits go in `.git-blame-ignore-revs`. **Checked:** `format.sh --check` in CI, CTest `plana_coding_style_check`.
- **Local-Only Content** (`local-only-content`): Assets whose license forbids redistribution and everything derived from them live only in gitignored paths (`content/local/<kind>/<asset>/`, `content/cooked/`, `build/`); never commit, upload or reference them from committed files. Tests and scripts that need them `SKIP` when missing. Details: ARCHITECTURE 6 `local-only-content`. **Checked:** CTest `plana_local_content_check` (committed data referencing `local/`). **Unchecked:** the rest.
- **Game Projects & Content Roots** (`game-projects`): A game or sample is `games/<name>/` with `plana_project.json` and a CMakeLists.txt calling `plana_add_game_project()`; never edit engine, top-level CMake or launcher files to add one. Content file paths start with `engine://` (root `content/`) or `game://` (the running game's `content/`). Details: ARCHITECTURE 6 `game-projects`. **Checked:** `cmake/PlanaGameProject.cmake` (configure), CTest `plana_content_paths_check`.
- **`auto` Only When the Type Is Obvious** (`auto-when-obvious`): Use `auto` only when the right-hand side spells the type (`static_cast<T>`, `std::make_unique<T>`, `T{...}`), and for iterators, lambdas and structured bindings. Always spell numeric/math types (`f32`, integer widths, glm types) and non-obvious return types. **Checked:** clang-tidy `custom-explicit-numeric-type` (`cmake/ClangTidyCustomChecks.yaml`).
- **One Axis Convention (Cameras Included)** (`axis-convention`): Right-handed, `+Y` up, meters; every entity (cameras and spot lights included) faces local `+Z` with local `-X` as its right. Only the renderer's view matrix flips to `-Z`; never add a `-Z` forward elsewhere. Details: ARCHITECTURE 3.3 (Axis Convention). **Checked:** old camera scenes fail to load until migrated. **Unchecked:** new code.
- **Interface-Only Inheritance** (`interface-only-inheritance`): Components and gameplay data are plain structs. Derive only from `I*` interfaces (virtual functions only, empty no-op defaults allowed, no data, no base); every derived type is `final`, no chains or `virtual` inheritance; keep the base clause on the declaration line. Only exception: a `final` adapter in `src/`/`tests/` over a base a third-party API requires (Jolt, Catch2). **Checked:** `cmake/CheckArchitecture.cmake`.
- **All Per-Tick Logic Is a Scheduled System** (`scheduled-systems`): Engine and game logic run only as named systems on `world::SystemScheduler`, never as calls added to `Runtime::StepFrame`. Name them `<module>.<system>` (games: `<project_name>.<system>`), order only with `After`/`Before`, and declare every touched component in `Reads`/`Writes` by reflection name (`"Transform"`). `Runtime::RegisterStageCallback` is only for tools and tests that observe frames. Details: ARCHITECTURE 3.3 (`SystemScheduler`), 6 `scheduled-systems`. **Checked:** `GameSystemRegistrar` (fixed-tick stages, name prefix), access check in assert builds + all-scenes test. **Unchecked:** field writes through `TryGet` pointers.
- **Workflow** (`workflow`): Open every change as a pull request against `main`; it merges automatically once CI passes, so leave nothing for a human to merge. Run full builds and suites by pushing and reading CI; locally run only what the change touches. Scratch outputs (comparison images, logs, extra build dirs, worktrees) go under `build/` and are deleted (`git worktree remove` for worktrees) once their change merges or is dropped; never hide leftovers with `.gitignore`. Where the engine cannot build, run `scripts/quick_check.sh` before pushing. Reports say which claims were measured and which are guesses, and runs are compared only with the same inputs (build, scene, content). Details: ARCHITECTURE 6 (`workflow`). **Unchecked.**
- **Multiplayer-Ready Basics** (`multiplayer-ready`): Keep the three principles of ARCHITECTURE 3.5 (`plana::net`): state changes only in fixed-tick systems and rendering only reads it; anything stored or sent outside the process names entities by `Uuid`, never `EntityId`; gameplay and simulation read input only as named actions/axes from the tick's `InputFrame`, never raw keys or OS events (those are for debug/tool input). Game code gets no clock, threads, files, environment, unseeded random or mutable global/static state, and reaches physics only through `gameplay::GamePhysics` (no step/sync/reset); use `GameStepInfo` time and `gameplay::MakeTickRandom`. **Checked:** banned includes in `games/*` (`cmake/CheckArchitecture.cmake`), banned calls/types and global state in `games/*` (clang-tidy `custom-game-*`), `GamePhysics` surface (compile-time), no raw input in `GameStepInfo`, agent RPCs refuse `entity_id`, assert on undefined input names.
- **Vulkan Stays in `engine/rhi/src`** (`vulkan-in-rhi`): Only `engine/rhi/src/` includes Vulkan/volk/VMA headers, names `vk*`/`Vk*`/`VK_*`/`Vma*`/`SDL_Vulkan_*`, or links their CMake targets; everything else (render, runtime, platform, tools, tests) speaks `rhi::` types. Need something Vulkan-only? Add a neutral `rhi::` type or call. Details: ARCHITECTURE 6 `vulkan-in-rhi`. **Checked:** `cmake/CheckArchitecture.cmake`.
- **Tuning Values Have One Source** (`tuning-single-source`): Code defines only a tuning domain's default values (struct member initializers, one default profile); every named profile lives only in the domain's JSON file under `content/config/`. The file's default profile must equal the struct defaults, so change both in the same commit. Details: ARCHITECTURE 6 `tuning-single-source`. **Checked:** `ProfileTuningPolicy::DefaultProfile` (no per-domain profile code), CTest static config audit (`TestWorldEcsAndScene.cpp`).
- **JSON Keys Come From C++ Names** (`json-keys-from-names`): A reflected field is registered as `.Field("Member", &Type::Member)` (`"Outer.Inner"` for a nested member); its JSON key is always derived as snake_case (`chassis_mass_kg`, `ramp_skin_shadow_tint`) and is the only spelling files, patches and agents accept. Hand-written JSON (SpringBone, surfaces, input, animgraph) uses snake_case keys too. Details: ARCHITECTURE 6 `json-keys-from-names`. **Checked:** `core::JsonKeyFromCppName` (no separate key argument), name = member in `cmake/CheckArchitecture.cmake`. **Unchecked:** hand-written JSON.
- **Units in Names and Types** (`unit-suffix`): A reflected float or vector field ends in its unit (`M`, `Kg`, `Sec`, `Deg`, `Rad`, `Mps`, `Kmh`, `Hz`, `Nm`, ... one spelling each: `Sec`, never `Seconds`) or in a unitless word (`Scale`, `Ratio`, `Weight`, ...). Angle fields are `core::Degrees` / `core::Radians`, converted only with `core::ToRadians` / `core::ToDegrees`. Details: ARCHITECTURE 6 `unit-suffix`. **Checked:** `TestUnitSuffixes.cpp` (with a shrink-only list of older names), angle types (compile-time). **Unchecked:** non-reflected locals and members.
- **Foreign Conventions in One File** (`source-conventions`): Axis, handedness and unit conversions from MMD (PMX/VMD), Unity (VRM 0.x) and -Z-facing glTF live only in `tools/cooker/include/plana/cooker/SourceConventions.h`; the cooker calls its `conventions::` functions instead of flipping signs inline. A new conversion gets a known-answer case in `tests/TestSourceConventions.cpp`. Details: ARCHITECTURE 6 `source-conventions`. **Checked:** sign flips and bare `MmdUnitToMeters` elsewhere in `tools/cooker` (`cmake/CheckArchitecture.cmake`), known answers (C++ and `tests/scripts/test_pmx_converter.py`). **Unchecked:** Python converters.
- **No Milestone Labels in Code** (`no-milestone-labels`): Comments and strings under `engine/`, `tools/` and `games/` say what the code does now, not which ROADMAP milestone or work item added it (`M7 path`, `M8 R2`, `Legacy M1/M2`); name the behavior instead ("older unclamped path", "procedural triangle / cube path"), and write "planned" for work that is not built yet. ROADMAP and test names may keep milestone names. Details: ARCHITECTURE 6 `no-milestone-labels`. **Checked:** `cmake/CheckArchitecture.cmake`.
- **Paths in Documents Exist** (`doc-paths-exist`): Every repository path a Markdown document names (`engine/...`, `scripts/...`, `content/...`, `docs/...`, ...) exists. When you rename or delete a file, fix the documents that name it in the same change. Details: ARCHITECTURE 6 `doc-paths-exist`. **Checked:** CTest `plana_doc_paths_check` (`cmake/CheckDocPaths.cmake`).
- **Type Suffixes Have Fixed Meanings** (`type-suffixes`): `Config` = what a system is created with (fixed for its lifetime), `Params` = values of a tuning profile in `content/config` (hot-reloaded; `Gpu*Params` are GPU constant blocks), `Settings` = per-frame values the renderer or debug draw reads (`render/RenderSettings.h`), `Desc` = description to create a resource or one binary record, `Options` = inputs of one call or command line, `State` = mutable runtime state, `Info` = read-only query result. Don't use synonyms (`Parameters`, `Param`, `Configuration`, `Cfg`, `Setting`, `Prefs`, `Opts`, `Option`, `Props`); only `*Component` and tuning `*Params` types are reflected. Details: ARCHITECTURE 6 `type-suffixes`. **Checked:** synonyms and reflected type names in `cmake/CheckArchitecture.cmake`. **Unchecked:** choosing the suffix that matches the meaning.
- **Functions Stay Under 200 Lines** (`function-size`): Keep every function at 200 lines or fewer; when one grows past that, split it into named steps (a stage method or a free function per step) instead of adding a `NOLINTNEXTLINE(readability-function-size)` marker. Markers exist only on older functions and their count may only go down. Details: ARCHITECTURE 6 `function-size`. **Checked:** clang-tidy `readability-function-size`, marker count in `cmake/CheckArchitecture.cmake`.
