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
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m3_pbr_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m3_gltf_pbr_csm_320x240.png --diff-out build/diff.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --devtools --scene scenes/m5_humanoid_showcase.scene.json --agent-port 19777
```
Regenerate a golden with `--capture tests/golden/<name>.png` (same flags, no `--golden`) only when the visual change is intended, and say why in the commit. All flags: `plana.exe --help`.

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

| Target | Path | Allowed Engine Dependencies | Key Boundary / Isolation |
| --- | --- | --- | --- |
| `plana::core` | `engine/core` | *(none)* | Memory, JobSystem, WorldPos64, Uuid, C++20 Reflection |
| `plana::platform` | `engine/platform` | `core` | InputFrame, InputActionMap, VFS, FileWatcher, conditional SDL3 |
| `plana::asset` | `engine/asset` | `core`, `platform` | CPU-only async `.passet`/`.avatar.json` loader (**zero** `rhi` dep) |
| `plana::rhi` | `engine/rhi` | `core`, `platform` | Thin Vulkan 1.3 + VMA + Slang, depth/stencil targets (`Vk*`/SDL3 isolated in `.cpp`) |
| `plana::render` | `engine/render` | `core`, `asset`, `rhi` | RenderGraph v2, Bindless PBR/Toon (**zero** `world`/`physics`/`anim` dep) |
| `plana::world` | `engine/world` | `core`, `platform` | Sparse-Set ECS (`World`, resources), `SystemScheduler`, `SceneSerializer`, `TuningStore`, `TuningDomainRegistry`, `DebugDrawBuffer` |
| `plana::physics` | `engine/physics` | `core`, `asset`, `world` | Jolt `JPH_DOUBLE_PRECISION` (`<Jolt/...>` isolated in `.cpp`, pure physics primitives only) |
| `plana::anim` | `engine/anim` | `core`, `asset`, `world` | CPU-only Humanoid anim/IK + deterministic `SpringBone` (`CustomState` / generic Hand IK, **zero** `rhi`/`render`/`physics` dep) |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `world`, `physics` *(+ `ai` once M12 lands)* | Genre-agnostic `IGameModule` lifecycle boundary (`games/*`, `samples/*`) |
| `plana::runtime` | `engine/runtime` | every engine module above except `rhi` *(+ `audio`, `ui`, `ai`, `net` once they land)* | Composition root, generic `CameraRigSystem`, Toon/PostProcess look `Tuning`, engine systems on the `SystemScheduler` stages (**zero** `agent`/`devtools` dep) |
| `plana::agent` | `engine/agent` | `runtime` | JSON-RPC 2.0 `AgentDispatcher` (`TuningDomainRegistry`), TCP IPC, `McpServerBridge` |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF 2.0 / VRM -> `.passet` + `.avatar.json` cooker |
| `plana::devtools` | `tools/devtools` | `runtime`, `render`, `agent` | Dear ImGui runtime DevTools via `OverlayDrawList` & `TuningDomainRegistry` (`!PLANA_HEADLESS_ONLY`) |
| `plana::cli_lib` | `tools/cli` | `runtime`, `agent`, `[devtools]` | `plana` CLI / headless runner / MCP host (accepts optional `IGameModule*`) |
| `plana::samples::vehicle_sandbox` | `samples/vehicle_sandbox` | `runtime`, `gameplay`, `cli_lib` | Content-layer vehicle gameplay (`VehicleSandboxModule`: enter/exit, arcade assists, steering Hand IK); executable `plana_vehicle_sandbox` generated from `plana_project.json` |

*Content-layer projects (`samples/*`, `games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake)). Scheduled M7–M14 targets (`plana::audio`, `plana::ui`, `plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).*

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
   - **Terminology Boundary**: `RuntimeConfig` = engine startup options (read once at `Runtime::Initialize`, restart required); `Tuning` (`*TuningStore` JSON, `tuning.patch`) = runtime-modifiable balance/parameter profiles; `Hot Reload` = zero-restart reload of watched files, today scenes, `Tuning` JSON, and the cooked asset manifest (Slang shaders land in M7, `.rml`/`.rcss` UI in M9; until then shader edits need a restart).
   - Never hardcode gameplay/physics tuning or balance constants (vehicle handling, character speeds, mission timers) in `.cpp` files; expose them via `Tuning` JSON.
   - Keep `engine/*` genre-agnostic and `STATIC`; put title-specific game rules in `games/` or `samples/` targets implementing `IGameModule` (`games/* -> engine/*`).
6. **Instance-Owned Subsystems (No Singletons for Simulation/Runtime)**:
   - Keep `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `DevToolsSession`, and `Agent` instance-owned (no global singletons) and inject instance ports/IDs via `RuntimeConfig` so single-PC multi-instance multiplayer debugging and deterministic tests work cleanly. Process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) is an explicit exception.
7. **Closed-Loop Verification**: Every new feature or bugfix must include automated Catch2 tests in `tests/`. The build enforces warnings-as-errors and clang-tidy (skipped with a warning when clang-tidy 22 is missing); CTest and CI check clang-format and the `cmake/Check*.cmake` rules. Linux CI always runs clang-tidy 22, so a green CI run is the reference result. A test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)` ([tests/TestGpu.h](tests/TestGpu.h)), never `SUCCEED`/`WARN` + `return`: it is reported as skipped locally and fails on CI runners that set `PLANA_REQUIRE_GPU=1` (Linux Lavapipe).
8. **DevTools Scope Cap (Runtime Debug Tool Only, No Authoring UI)**: **DevTools** (`plana::devtools`, `plana --devtools`, `plana_devtools`) is the human-facing runtime debug UI (Dear ImGui) for viewing live state while playing and tweaking values with Patch-Back to `.scene.json` + Hot Reload; it is **not** an authoring editor (world edits are made by AI agents via `plana::agent`/MCP).
   - **Terminology**: **DevTools** = the whole tool; its panels are **Viewport**, **Hierarchy**, **Inspector** (fields of the selected entity, i.e. `FieldFlags::Inspectable`), **Tuning**, and **Diagnostics**; **`Inspect()`** / `subsystem.inspect` / `--inspect` = the engine-wide JSON state-exposure protocol (not the UI). Never call any of these an "Editor" (reserved for external DCC tools such as Blender). Engine modules (`render`, `world`, ...) must not name the tool in identifiers (types, functions, fields, file names): use neutral terms (`SetViewportCompositionMode`, `DefaultExpanded`); comments may mention it as a consumer.
   - **Cap**: Only `TypeDescriptor` reflection sliders, dynamic-profile `Tuning` sliders, and the M8 Play/Edit modes (picking + 3D TRS gizmo; see [docs/ROADMAP.md](docs/ROADMAP.md) M8). No domain-specific panels or authoring UI (assembly buttons, sculpt brushes, spline/node-graph/timeline editors, asset browsers); entity/prefab creation goes through AI/MCP scripts, Blender only authors assets via glTF `extras` + `tools/cooker` and never writes scene files.
   - **Saving**: Saves patch only edited fields into the loaded scene (`SceneSerializer::PatchSceneFile`), never simulated state. Agents save only on an explicit request or at the end of a headless batch job.
9. **ECS State Placement & FieldFlags**:
   - **3-Tier Placement**: Per-entity persistent/replicated data -> **ECS Component** (pure value struct); shared balance constants -> **`TuningStore` JSON**; runtime SDK handles/caches (`JPH::BodyID`, `VkBuffer`, poses) -> **Private subsystem tables** keyed by `EntityId` + `WorldLifecycleSubscription`.
   - **Links, Flags & Iteration**: Persist cross-entity links via `core::Uuid` (never `EntityId`); tag persistent fields `FieldFlags::Default`, command inputs `Inspectable | LiveTunable` (`LiveTunable` = runtime-editable by DevTools/agent), and derived telemetry `Inspectable`; use `QueueDestroyEntity` (never structural mutation) inside `EachDeterministic`.
10. **Single Source of Truth**: Keep [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) directly up to date when architectural boundaries or milestone plans evolve. Keep each rule here to a few lines; put usage, examples, and rationale in code comments or those docs.
11. **Formatting Is Mechanical**: Run `scripts/format.sh` (or `scripts/format.ps1`) before committing; never hand-format code or JSON data. C++ writers emit JSON with `core::ToCanonicalJsonText` (never `dump(2)`), Python tools with `scripts/format_json.py`. Pure reformatting commits go in `.git-blame-ignore-revs`.
12. **Local-Only Content (`content/local/<kind>/<asset>/`)**: Assets whose license forbids redistribution (e.g. official miHoYo MMD models, most MMD motions and music) live only under the gitignored `content/local/`, grouped by kind (`models/`, `scenes/`, ...), with the original readme/license beside each asset. Write every derived output (converted models, cooked `.passet`, scenes, screenshots, goldens) only to ignored paths (`content/local/`, `content/cooked/`, `build/`); never commit, upload, or reference them from committed scenes, golden tests, or packages (committed data files that reference `local/` fail CTest `plana_local_content_check`, [cmake/CheckLocalContentRefs.cmake](cmake/CheckLocalContentRefs.cmake)). Tests or scripts that use them must skip (Catch2 `SKIP`) when the files are missing.
13. **Game Projects Are Descriptor-Driven (`plana_project.json`)**: Every `samples/<name>/` or `games/<name>/` project ships a `plana_project.json` (schema in [cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake); `name` = directory name, `game_module` = `IGameModule::GetName()`) and a CMakeLists.txt that defines its `IGameModule` STATIC library and then calls `plana_add_game_project()`. Never hand-write a game `main()`, add a project to the top-level `CMakeLists.txt`, `cmake/VerifyModuleDag.cmake`, or `scripts/launcher.ps1`, or link a game module into the engine-only `plana` runner: the descriptor generates the executable, the DAG check, `<bin>/projects.json`, and the launcher menu. Scenes whose interactions need game rules declare `"required_game_module"` in their header (every project's `default_scene` must).
14. **No C-Style Casts**: Use named casts (`static_cast`, `reinterpret_cast`, `const_cast`, `std::bit_cast`) instead of `(T)Expr` or functional `T(Expr)` casts on built-in types; only the `(void)Expr` discard is allowed. Enforced by clang-tidy `google-readability-casting` (warnings-as-errors).
15. **`auto` Only When the Type Is Obvious**: Use `auto` only when the type is spelled on the right-hand side (`static_cast<T>`, `std::make_unique<T>`, `T{...}`), for iterators, lambdas, and structured bindings. Always spell numeric/math types (`f32`/`f64`, integer widths, glm types) and non-obvious return types. Enforced by clang-tidy `custom-explicit-numeric-type` ([cmake/ClangTidyCustomChecks.yaml](cmake/ClangTidyCustomChecks.yaml), where the clang-tidy supports custom checks).
16. **One Axis Convention (Cameras Included)**: Right-handed, `+Y` up, meters; every entity, cameras included, faces local `+Z` with local `-X` as its right (`TransformComponent::GetForward()`/`GetRight()`). Only the renderer's view matrix (`CameraData::ComputeCameraRelativeView`) flips to `-Z` view space; never reintroduce a `-Z` forward elsewhere. v1 scenes with a camera must be migrated with `scripts/migrate_scene_camera_forward.py`.
17. **Interface-Only Inheritance**: ECS components and gameplay data are plain structs; share behavior through composition and free functions. Derive only from `I*` interfaces (virtual functions only, empty default no-op hooks allowed, no data, no base of their own); every derived type is `final`, no chains or `virtual` inheritance. Keep the base clause on the declaration line. The only exception is a `final` adapter in `src/`/`tests/` over a base a third-party API requires (Jolt, Catch2). Enforced by [cmake/CheckArchitecture.cmake](cmake/CheckArchitecture.cmake) (`THIRD_PARTY_BASE_REGEX`).
18. **All Per-Tick Logic Is a Scheduled System**: Engine subsystems and game modules run only as named systems on `world::SystemScheduler` (`Runtime::GetSystems()`); never add direct calls to `Runtime::StepFrame`. Name them `<module>.<system>` (games: `<project_name>.<system>` via `IGameModule::OnRegisterSystems`), pick a `SystemStage` and order within it only with `After`/`Before` (anchors in [GameModule.h](engine/gameplay/include/plana/gameplay/GameModule.h)), and declare `Reads`/`Writes`. `Runtime::RegisterStageCallback` is only for tools and tests that observe frames (DevTools, test hooks), never for simulation or game logic. World-wide per-tick data goes in World resources (`World::SetResource`), per-entity data in components (rule 9). Details: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) `SystemScheduler`.
19. **Workflow**: Open every change as a pull request against `main`; it merges automatically once CI passes, so leave nothing for a human to merge. Run full builds and test suites by pushing the branch and reading its CI checks; locally run only what the change touches.
