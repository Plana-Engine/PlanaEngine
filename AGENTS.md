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

# Headless-load every gitignored content/local scene (CI never sees them; -All adds committed scenes, -Render uses the GPU)
powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1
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
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene engine://scenes/m3_pbr_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m3_gltf_pbr_csm_320x240.png --diff-out build/diff.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --devtools --scene engine://scenes/m5_humanoid_showcase.scene.json --agent-port 19777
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

*Content-layer projects (`games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake)). Scheduled M9–M16 targets (`plana::ui`, `plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).*

---

## 3. Coding & Architecture Guardrails

1. **Naming**: Everything is `PascalCase` (types, enumerators, functions, variables, parameters, fields, `.h`/`.cpp` file names) except namespaces and directories (`lower_case`, matching CMake targets: `plana::core` in `engine/core/include/plana/core/`) and macros (`PLANA_*`). No `Plana`/`plana_` or Hungarian (`F`, `E`, `b`) prefixes. Enforced by clang-tidy `readability-identifier-naming`, [cmake/CheckStyle.cmake](cmake/CheckStyle.cmake) (file names), and [cmake/CheckArchitecture.cmake](cmake/CheckArchitecture.cmake) (prefixes).
2. **Header Isolation**: Never include OS/SDK/third-party headers (Windows, sockets, SDL3, Vulkan, ImGui, fastgltf, stb, Tracy, ...) in public headers (`engine/*/include/**`, `tools/*/include/**`); isolate them in `.cpp` files via PIMPL or opaque handles. The full banned list is enforced by [cmake/CheckArchitecture.cmake](cmake/CheckArchitecture.cmake).
3. **Headless & Determinism First**:
   - Every subsystem must compile and pass tests under both `PLANA_HEADLESS_ONLY=ON` and `PLANA_HEADLESS_ONLY=OFF`.
   - Gameplay and simulation consume `plana::platform::InputFrame` snapshots, never raw OS input events.
4. **Global Visibility (`Inspect()`) & Clean Protocol Streams**:
   - Major subsystems expose `nlohmann::json Inspect() const` so the CLI and `plana::agent` can query live engine state.
   - When structured JSON or MCP (`--mcp`, `--inspect`, `--rpc`) owns `stdout`, keep console logging silenced (`core::Logger::SetConsoleEnabled(false)`) before subsystem init so protocol streams are never polluted.
5. **Data-Driven Tuning, Hot Reload & Engine/Game Separation**:
   - **Terminology Boundary**: `RuntimeConfig` = engine startup options (read once at `Runtime::Initialize`, restart required); `Tuning` (`*TuningStore` JSON, `tuning.patch`) = runtime-modifiable balance/parameter profiles; `Hot Reload` = zero-restart reload of watched files (which kinds: [docs/ROADMAP.md](docs/ROADMAP.md)).
   - Never hardcode gameplay/physics tuning or balance constants (vehicle handling, character speeds, mission timers) in `.cpp` files; expose them via `Tuning` JSON.
   - Keep `engine/*` genre-agnostic and `STATIC`; put title-specific game rules in `games/` targets implementing `IGameModule` (`games/* -> engine/*`).
6. **Instance-Owned Subsystems (No Singletons for Simulation/Runtime)**:
   - Keep `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `DevToolsSession`, and `Agent` instance-owned (no global singletons) and inject instance ports/IDs via `RuntimeConfig` so single-PC multi-instance multiplayer debugging and deterministic tests work cleanly. Process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) is an explicit exception.
7. **Closed-Loop Verification**: Every new feature or bugfix must include automated Catch2 tests in `tests/`. The build enforces warnings-as-errors and clang-tidy (skipped with a warning when clang-tidy 22 is missing); CTest and CI check clang-format and the `cmake/Check*.cmake` rules. Linux CI always runs clang-tidy 22 (PR runs reuse cached results for files whose inputs did not change; main pushes check every file), so a green CI run is the reference result. A test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)` ([tests/TestGpu.h](tests/TestGpu.h)), never `SUCCEED`/`WARN` + `return`: it is reported as skipped locally and fails on CI runners that set `PLANA_REQUIRE_GPU=1` (Linux Lavapipe).
8. **DevTools Is a Debug Tool, Not an Authoring UI**: DevTools (`plana::devtools`) only views and tweaks live state (reflection/`Tuning` sliders, M9 Play/Edit modes); never add authoring UI. World edits go through AI agents (`plana::agent`/MCP), and Blender authors assets only, never scene files. Saving writes only authored changes onto the scene file (agent edits recorded in `Runtime::GetSceneEdits()`, Inspector fields via `PatchSceneFile`), never the live world or simulated state; agents save only when asked or at the end of a headless batch job. Scope: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) DevTools Scope Cap.
9. **ECS State Placement & FieldFlags**:
   - **3-Tier Placement**: Per-entity persistent/replicated data -> **ECS Component** (pure value struct); shared balance constants -> **`TuningStore` JSON**; runtime SDK handles/caches (`JPH::BodyID`, `VkBuffer`, skinning matrices) -> **Private subsystem tables** keyed by `EntityId` + `WorldLifecycleSubscription`.
   - **No Hidden Carried State**: State a later tick reads back (timers, smoothed inputs, previous poses, simulation tails) lives on the entity: small values as `Inspectable` telemetry fields of the owning component, large ones in a `MarkRuntimeOnly()` runtime component (never saved, kept across hot reload). Subsystem tables hold only caches whose loss never changes results (`ResetCaches()`).
   - **Links, Flags & Iteration**: Link entities with `world::EntityRef` (saves the `core::Uuid`, `World::Resolve` refreshes the `EntityId` cache; never store a bare `EntityId` in a component, checked by [cmake/CheckArchitecture.cmake](cmake/CheckArchitecture.cmake), and never link by name); tag persistent fields `FieldFlags::Default`, command inputs `Inspectable | LiveTunable` (`LiveTunable` = runtime-editable by DevTools/agent), and derived telemetry `Inspectable`; use `QueueDestroyEntity` (never structural mutation) inside `EachDeterministic`.
10. **Single Source of Truth**: Keep [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) directly up to date when architectural boundaries or milestone plans evolve. Keep each rule here to a few lines; put usage, examples, and rationale in code comments or those docs. Research and engine-comparison notes go in `docs/research/`; they are reference only, never the source of a decision.
11. **Formatting Is Mechanical**: Run `scripts/format.sh` (or `scripts/format.ps1`) before committing; never hand-format code or JSON data. C++ writers emit JSON with `core::ToCanonicalJsonText` (never `dump(2)`), Python tools with `scripts/format_json.py`. Pure reformatting commits go in `.git-blame-ignore-revs`.
12. **Local-Only Content (`content/local/<kind>/<asset>/`)**: Assets whose license forbids redistribution (e.g. official miHoYo MMD models, most MMD motions and music) live only under the gitignored `content/local/`, grouped by kind (`models/`, `scenes/`, ...), with the original readme/license beside each asset. Write every derived output (converted models, cooked `.passet`, scenes, screenshots, goldens) only to ignored paths (`content/local/`, `content/cooked/`, `build/`); never commit, upload, or reference them from committed scenes, golden tests, or packages (committed data files that reference `local/` fail CTest `plana_local_content_check`, [cmake/CheckLocalContentRefs.cmake](cmake/CheckLocalContentRefs.cmake)). Tests or scripts that use them must skip (Catch2 `SKIP`) when the files are missing.
13. **Game Projects Are Descriptor-Driven (`plana_project.json`)**: Every `games/<name>/` project (demos and real titles alike; `"kind"` is `"sample"` or `"game"`) is a `plana_project.json` (`name` = directory name, `game_module` = `IGameModule::GetName()`) plus a CMakeLists.txt that builds its `IGameModule` STATIC library and calls `plana_add_game_project()`; the executable, DAG check, and launcher entry are generated, so never edit engine, top-level CMake, or launcher files to add a game. Scenes that need game rules declare `"required_game_module"` and live in that game's `content/scenes/`; engine scenes (root `content/`) never declare it (engine components such as `Vehicle` may still appear there as props, and tests that need game rules attach the module themselves). Game-rule state an agent needs to play (driving or not, score, mission step) goes in `IGameModule::Inspect()` (agent `subsystem.inspect` `game`, `sim.step` `observe.game`); it runs only on request and must not change state. A project folder holds only `plana_project.json`, `CMakeLists.txt`, `README.md`, `include/plana/games/<name>/`, `src/`, `tests/`, and `content/` (its own content root, with only `config/ models/ motions/ music/ prefabs/ scenes/ ui/` plus gitignored `local/ cooked/`, the same names as the root `content/`); anything else fails configuration, so add a new kind to that list first. Content file paths in code and data (scenes, config, LUTs, `default_scene`) carry an explicit root prefix: `engine://` for the root `content/`, `game://` for the running game's `games/<name>/content/` (mounted from `IGameModule::GetProjectName()`). A prefix-less path never reaches a content root (reads fail and the VFS logs it; `ListFiles` needs an `alias://` directory), and `engine/x` is not a spelling of `engine://x`. A game's `content/` never holds a file at the same relative path as the root `content/`, and engine content never references `game://` or declares `required_game_module`; CTest `plana_content_paths_check` ([cmake/CheckContentPaths.cmake](cmake/CheckContentPaths.cmake)) enforces these plus prefixed paths in data. Content only one game uses (its scenes, its tuning) lives in its own `content/`; engine tests and showcases use `engine://` only. Cooked asset keys (`pbr_test_kit/mesh_0`) are not file paths and take no prefix. Boxes, spheres and planes are `StaticMesh` with the built-in keys `engine://primitives/box`, `engine://primitives/sphere`, `engine://primitives/plane` (no file behind them; there is no separate primitive component), and `engine://materials/checker` is the built-in checker material (an empty material on a primitive = default solid); old scenes convert with `scripts/migrate_scene_procedural_mesh.py`. Details: [cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake).
14. **No C-Style Casts**: Use named casts (`static_cast`, `reinterpret_cast`, `const_cast`, `std::bit_cast`) instead of `(T)Expr` or functional `T(Expr)` casts on built-in types; only the `(void)Expr` discard is allowed. Enforced by clang-tidy `google-readability-casting` (warnings-as-errors).
15. **`auto` Only When the Type Is Obvious**: Use `auto` only when the type is spelled on the right-hand side (`static_cast<T>`, `std::make_unique<T>`, `T{...}`), for iterators, lambdas, and structured bindings. Always spell numeric/math types (`f32`/`f64`, integer widths, glm types) and non-obvious return types. Enforced by clang-tidy `custom-explicit-numeric-type` ([cmake/ClangTidyCustomChecks.yaml](cmake/ClangTidyCustomChecks.yaml), where the clang-tidy supports custom checks).
16. **One Axis Convention (Cameras Included)**: Right-handed, `+Y` up, meters; every entity, cameras included, faces local `+Z` with local `-X` as its right (`TransformComponent::GetForward()`/`GetRight()`); a `SpotLightComponent` shines along its entity's `+Z`. Only the renderer's view matrix (`CameraData::ComputeCameraRelativeView`) flips to `-Z` view space; never reintroduce a `-Z` forward elsewhere. v1 scenes with a camera must be migrated with `scripts/migrate_scene_camera_forward.py`.
17. **Interface-Only Inheritance**: ECS components and gameplay data are plain structs; share behavior through composition and free functions. Derive only from `I*` interfaces (virtual functions only, empty default no-op hooks allowed, no data, no base of their own); every derived type is `final`, no chains or `virtual` inheritance. Keep the base clause on the declaration line. The only exception is a `final` adapter in `src/`/`tests/` over a base a third-party API requires (Jolt, Catch2). Enforced by [cmake/CheckArchitecture.cmake](cmake/CheckArchitecture.cmake) (`THIRD_PARTY_BASE_REGEX`).
18. **All Per-Tick Logic Is a Scheduled System**: Engine subsystems and game modules run only as named systems on `world::SystemScheduler` (`Runtime::GetSystems()`); never add direct calls to `Runtime::StepFrame`. Name them `<module>.<system>` (games: `<project_name>.<system>` via `IGameModule::OnRegisterSystems`, whose `GameSystemRegistrar` only adds systems, only in fixed-tick stages, only under that prefix, and skips them on paused ticks), pick a `SystemStage` and order within it only with `After`/`Before` (anchors in [GameModule.h](engine/gameplay/include/plana/gameplay/GameModule.h)), and declare every component it touches in `Reads`/`Writes` by reflection name (`"Transform"`, not `"TransformComponent"`); builds with asserts check this and tests fail on undeclared access (adding/removing a component needs `Writes`; RenderSync/Render systems never add/remove components or create/destroy entities, and may not write a component a fixed-tick system reads). `Runtime::RegisterStageCallback` is only for tools and tests that observe frames (DevTools, test hooks), never for simulation or game logic. World-wide per-tick data goes in World resources (`World::SetResource`), per-entity data in components (rule 9). Details: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) `SystemScheduler`.
19. **Workflow**: Open every change as a pull request against `main`; it merges automatically once CI passes, so leave nothing for a human to merge. Run full builds and test suites by pushing the branch and reading its CI checks; locally run only what the change touches.
20. **Physical Light Units**: `DirectionalLight.IlluminanceLux` (lux), `PointLight`/`SpotLight.IntensityLm` (lumens; cd = lm / 4π, so a spot's cone never changes its brightness; datasheet lumens convert with `light_units::SpotLumensFromFixtureLumens`), `Environment.SkyLuminanceNits` (cd/m²), and `Camera.ExposureEv100` (higher = darker). `RenderSync` pre-exposes them by 1 / (1.2 · 2^EV100), so Toon/bloom/fog tuning values and material emissive stay display-relative and never need unit changes. Start from real-world values in [LightUnits.h](engine/world/include/plana/world/LightUnits.h), and fix brightness in this order: lights = real values, whole image = camera `exposure_ev100` (then engine `exposure_compensation_ev`), look = Toon/postprocess profiles. Scenes below `schema_version` 3 that hold lights convert with `scripts/migrate_scene_light_units.py`.
21. **Multiplayer-Ready Basics**: Even without netcode, keep the three principles in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) 3.5 (`plana::net`): game state changes only in fixed-tick systems and rendering only reads it; anything stored or sent outside the process refers to entities by `Uuid`, never `EntityId` (agent RPCs take `uuid` or a unique `name` and refuse `entity_id`); gameplay reacts to named `InputActionMap` actions/axes from the tick's `InputFrame`, never to raw keys or OS events (raw keys are for debug/tool input only; reading a name no input context defines fails an assert). Game code gets no clock, threads, files or unseeded random numbers (checked by `cmake/CheckArchitecture.cmake`); use `GameStepInfo` time and `gameplay::MakeTickRandom`.
