# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is an **AI-First AAA Open-World Game Engine** targeting both realistic PBR and high-end subculture (NPR/PBR hybrid) visuals, built with C++20, CMake + Ninja, vcpkg Manifest Mode, SDL3, Vulkan 1.3, VMA, and Slang.

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) before making architectural changes.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build with SDL3 window + Dear ImGui DevTools + offline cooker + headless + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Fast incremental build only (skip full CTest suite during inner-loop edits)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug -SkipTests

# Release build + 1080p PBR/CSM/IBL benchmark (>= 60 FPS gate)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m3.ps1
# 1080p Toon character + SpringBone + DoF/Bloom/grading benchmark (>= 60 FPS gate on all 3 M6 scenes)
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m6.ps1

# Pure headless build (no SDL3 / ImGui / GUI dependency) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Interactive human developer launcher + live log window (AI agents: pass -NonInteractive)
.\run_plana.bat -NonInteractive
# Open a registered game / sample project (samples/*|games/*/plana_project.json) in a window
powershell -ExecutionPolicy Bypass -File scripts/launcher.ps1 -Action game:vehicle_sandbox
```

### Cross-Platform CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset headless-debug
cmake --workflow --preset windows-debug
cmake --workflow --preset windows-release
```

### Run Asset Cooker, Headless PBR, DevTools, MCP & Visual Golden Diff Directly
```powershell
# Cook glTF 2.0 / VRM (.gltf/.glb/.vrm) into Content-Addressed .passet + .avatar.json + asset_manifest.json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix pbr_test_kit --json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/character_mannequin/character_mannequin.gltf --output content/cooked --prefix character_mannequin --json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/mpfb2_human/mpfb2_human.glb --output content/cooked --prefix mpfb2_human --json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/vroid_sample_a/vroid_sample_a.vrm --output content/cooked --prefix vroid_sample_a --json
# Toon test kit: `<model>.cook.json` sidecar assigns Toon part roles + FaceSdf / Ramp / MatCap textures (regenerate sources with scripts/build_m6_toon_kit.py)
.\build\windows-debug\bin\plana_cooker.exe --input content/models/toon_test_kit/toon_test_kit.gltf --output content/cooked --prefix toon_test_kit --json

# Headless CLI, PBR / Vehicle / Humanoid Showcase Golden Diff, MCP stdio, and Docked Dear ImGui DevTools
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m3_pbr_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m3_gltf_pbr_csm_320x240.png
.\build\windows-debug\bin\plana_vehicle_sandbox.exe --headless --render --content-root content --frames 4 --width 320 --height 240 --golden tests/golden/m4_vehicle_sandbox_320x240.png
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m5_humanoid_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m5_humanoid_showcase_320x240.png
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m6_character_closeup.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m6_character_closeup_320x240.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --devtools --scene scenes/m5_humanoid_showcase.scene.json --agent-port 19777
.\build\windows-debug\bin\plana_devtools.exe --scene scenes/m5_humanoid_showcase.scene.json
```

### Formatting (clang-format 22.1.3, enforced in CI and by CTest `plana_coding_style_check`)
Install: Visual Studio "C++ Clang tools for Windows" component (bundles 22.1.3) or `pip install clang-format==22.1.3`. Other major versions format differently: the CTest check skips the format part with a warning, and the scripts warn.
```bash
scripts/format.sh            # format all tracked C++ files and canonical JSON data files in place (Windows: scripts/format.ps1)
scripts/format.sh --check    # CI gate; exits non-zero on any unformatted file
git config core.hooksPath .githooks   # optional: pre-commit check of staged C++ files
```

### Run Specific Catch2 Tests
```powershell
# ECS/schema/content static guardrails, subsystem suites, or list all available tags
.\build\windows-debug\bin\plana_tests.exe "[guardrails]"
.\build\windows-debug\bin\plana_tests.exe "[world]" # also: "[agent]", "[asset][cooker]", "[rhi][m3]", "[devtools][m3]"
.\build\windows-debug\bin\plana_tests.exe "[physics][m4]" # also: "[physics][ragdoll][m5]", "[anim][retarget][m5]"
.\build\windows-debug\bin\plana_tests.exe "[determinism][m5]" # also: "[render][pbr][golden]", "[render][humanoid][m5]"
.\build\windows-debug\bin\plana_tests.exe "[render][toon][m6]" # also: "[anim][springbone][m6]", "[cooker][toon][m6]", "[runtime][tuning][toon][m6]"
.\build\windows-debug\bin\plana_tests.exe --list-tags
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
| `plana::world` | `engine/world` | `core`, `platform` | Sparse-Set ECS (`World`), `SceneSerializer`, `TuningStore`, `TuningDomainRegistry`, `DebugDrawBuffer` |
| `plana::physics` | `engine/physics` | `core`, `asset`, `world` | Jolt `JPH_DOUBLE_PRECISION` (`<Jolt/...>` isolated in `.cpp`, pure physics primitives only) |
| `plana::anim` | `engine/anim` | `core`, `asset`, `world` | CPU-only Humanoid anim/IK + deterministic `SpringBone` (`CustomState` / generic Hand IK, **zero** `rhi`/`render`/`physics` dep) |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `world`, `physics` *(+ `ai` once M9 lands)* | Genre-agnostic `IGameModule` lifecycle boundary (`games/*`, `samples/*`) |
| `plana::runtime` | `engine/runtime` | `core`..`gameplay` *(subsystems)* | Composition root, generic `CameraRigSystem`, Toon/PostProcess look `Tuning` & 8-stage loop (**zero** `agent`/`devtools` dep) |
| `plana::agent` | `engine/agent` | `runtime` | JSON-RPC 2.0 `AgentDispatcher` (`TuningDomainRegistry`), TCP IPC, `McpServerBridge` |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF 2.0 / VRM -> `.passet` + `.avatar.json` cooker |
| `plana::devtools` | `tools/devtools` | `runtime`, `render`, `agent` | Dear ImGui runtime DevTools via `OverlayDrawList` & `TuningDomainRegistry` (`!PLANA_HEADLESS_ONLY`) |
| `plana::cli_lib` | `tools/cli` | `runtime`, `agent`, `[devtools]` | `plana` CLI / headless runner / MCP host (accepts optional `IGameModule*`) |
| `plana::samples::vehicle_sandbox` | `samples/vehicle_sandbox` | `runtime`, `gameplay`, `cli_lib` | Content-layer vehicle gameplay (`VehicleSandboxModule`: enter/exit, arcade assists, steering Hand IK); executable `plana_vehicle_sandbox` generated from `plana_project.json` |

*Content-layer projects (`samples/*`, `games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake)). Scheduled M8–M11 targets (`plana::audio`, `plana::ui`, `plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](cmake/VerifyModuleDag.cmake).*

---

## 3. Coding & Architecture Guardrails

1. **No Prefix & Unified PascalCase Rule**:
   - Never prefix C++ classes, structs, enums, functions, or variables with `Plana`, `plana_`, or Hungarian prefixes (`F`, `E`, `b`).
   - **Namespaces & Directory Names**: `lower_case` (`plana::core`, `engine/core/include/plana/core/`) matching CMake targets (`plana::core`, `plana::runtime`).
   - **Source & Header Filenames**: `PascalCase` (`JobSystem.h`, `JobSystem.cpp`, `InputFrame.h`).
   - **Types / Enums / Enumerators / Functions / Methods / Variables / Parameters / Fields**: `PascalCase` (`JobSystem`, `Dispatch`, `ParallelFor`, `WorkerCount`, `DeltaSeconds`).
   - **Preprocessor Macros**: `PLANA_*` (`PLANA_ASSERT`, `PLANA_VERIFY`, `PLANA_LOG_INFO`).
2. **Header Isolation (< 10s Incremental Builds)**: Never `#include <Windows.h>`, `<WinSock2.h>`, `<sys/socket.h>`, `<SDL3/SDL.h>`, `<vulkan/vulkan.h>`, `<imgui.h>`, `<fastgltf/...>`, `<stb_image.h>`, or `<tracy/...>` in public headers (`engine/*/include/**`, `tools/*/include/**`). Isolate OS/SDK/third-party headers inside `.cpp` files via PIMPL or opaque handles.
3. **Headless & Determinism First**:
   - Every subsystem must compile and pass tests under both `PLANA_HEADLESS_ONLY=ON` and `PLANA_HEADLESS_ONLY=OFF`.
   - Gameplay and simulation consume `plana::platform::InputFrame` snapshots, never raw OS input events.
4. **Global Visibility (`Inspect()`) & Clean Protocol Streams**:
   - Major subsystems expose `nlohmann::json Inspect() const` so `plana::cli` and `plana::agent` can query live engine state.
   - When structured JSON or MCP (`--mcp`, `--inspect`, `--rpc`) owns `stdout`, keep console logging silenced (`core::Logger::SetConsoleEnabled(false)`) before subsystem init so protocol streams are never polluted.
5. **Data-Driven Tuning, Hot Reload & Engine/Game Separation**:
   - **Terminology Boundary**: `RuntimeConfig` = engine startup options (read once at `Runtime::Initialize`, restart required); `Tuning` (`*TuningStore` JSON, `tuning.patch`) = runtime-modifiable balance/parameter profiles (zero-restart); `Hot Reload` = automatic zero-restart reflection of edited files (`Tuning` JSON, Slang shaders, scenes, materials, `.rml`/`.rcss` UI). Today only scenes, `Tuning` JSON, and the cooked asset manifest are watched; Slang shader Hot Reload lands in M7 and `.rml`/`.rcss` in M8, so until then shader edits need a process restart.
   - Never hardcode gameplay/physics tuning or balance constants (vehicle handling, character speeds, mission timers) in `.cpp` files; expose them via declarative `Tuning` JSON configs supporting zero-restart `Hot Reload`.
   - Keep `engine/*` (`plana::gameplay`, etc.) genre-agnostic and statically linked (`STATIC`); place title-specific game rules in separate `games/` or `samples/` targets implementing `IGameModule` (`games/* -> engine/*`), relying on JSON/Slang `Hot Reload` for data/shaders and snapshot restore for fast C++ restarts.
6. **Instance-Owned Subsystems (No Singletons for Simulation/Runtime)**:
   - Keep `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `DevToolsSession`, and `Agent` instance-owned (no global singletons) and inject instance ports/IDs via `RuntimeConfig` so single-PC multi-instance multiplayer debugging and deterministic tests work cleanly. Process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) is an explicit exception.
7. **Closed-Loop Verification**: Every new feature or bugfix must include automated Catch2 tests in `tests/` and compile cleanly with warnings-as-errors (`/W4 /WX` on MSVC, `-Wall -Wextra -Wpedantic -Werror` on Clang/GCC), `clang-format`, and `clang-tidy`. A test that cannot start the GPU/`Runtime` it needs calls `PLANA_TEST_GPU_UNAVAILABLE(Reason)` ([tests/TestGpu.h](tests/TestGpu.h)), never `SUCCEED`/`WARN` + `return`: it is reported as skipped locally and fails on CI runners that set `PLANA_REQUIRE_GPU=1` (Linux Lavapipe).
8. **DevTools Scope Cap (Runtime Debug Tool Only — 100% Generic Reflection, No Authoring UI)**: **DevTools** (`plana::devtools`, `plana --devtools`, `plana_devtools`) is the human-facing runtime debug UI (Dear ImGui) for viewing live state while playing and tweaking values with Patch-Back to `.scene.json` + Hot Reload; it is **not** an authoring editor (world edits are made by AI agents via `plana::agent`/MCP). Terminology: **DevTools** = the whole tool; its panels are **Viewport**, **Hierarchy**, **Inspector** (fields of the selected entity, i.e. `FieldFlags::Inspectable`), **Tuning**, and **Diagnostics**; **`Inspect()`** / `subsystem.inspect` / `--inspect` = the engine-wide JSON state-exposure protocol (not the UI); never call any of these an "Editor" (reserved for external DCC tools such as Blender). Engine modules (`render`, `world`, ...) must not name the tool: use neutral terms (`SetViewportCompositionMode`, `DefaultExpanded`). Keep it strictly capped (`F1` in-game overlay + pure `TypeDescriptor` reflection sliders + dynamic-profile `Tuning` sliders + M7 3D TRS gizmo Patch-Back). Never add bespoke domain-specific inspector panels, entity/component assembly buttons, terrain sculpting brushes, road/spline editors, node-graph editors, timeline sequencers, or asset browsers in C++; handle entity/prefab creation via AI/MCP scripts and spatial/curve authoring via Blender glTF custom properties (`extras`) + `tools/cooker`.
9. **ECS State Placement & FieldFlags**:
   - **3-Tier Placement**: Per-entity persistent/replicated data -> **ECS Component** (pure value struct); shared balance constants -> **`TuningStore` JSON**; runtime SDK handles/caches (`JPH::BodyID`, `VkBuffer`, poses) -> **Private subsystem tables** keyed by `EntityId` + `WorldLifecycleSubscription`.
   - **Links, Flags & Iteration**: Persist cross-entity links via `core::Uuid` (never `EntityId`); tag persistent fields `FieldFlags::Default`, command inputs `Inspectable | LiveTunable` (`LiveTunable` = runtime-editable by DevTools/agent), and derived telemetry `Inspectable`; use `QueueDestroyEntity` (never structural mutation) inside `EachDeterministic`.
10. **Single Source of Truth**: Keep [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) directly up to date when architectural boundaries or milestone plans evolve.
11. **Formatting Is Mechanical**: Run `scripts/format.sh` (or `scripts/format.ps1`) before committing C++ changes; never hand-format code. The style (`.clang-format`, clang-format 22.1.3, checked in CI) is tuned for line-local diffs: 120 columns; calls/declarations stay on one line while they fit, otherwise every parameter/argument goes on its own line with the closing paren on its own line; constructor initializers are always one per line (leading comma); no column alignment of any kind (indents are always multiples of 4); no single-line function/lambda/`if`/loop bodies except empty ones; braces are always inserted; a `template<>` header is always on its own line. Pure reformatting commits go in `.git-blame-ignore-revs`. JSON data files under `content/`, `samples/`, and `games/` (`.scene.json`, tuning/config, `plana_project.json`, sidecars) are also mechanical: they must be in the canonical layout (`plana::core::ToCanonicalJsonText` in C++, `scripts/format_json.py` in Python, checked by `scripts/format.sh --check` in CI) so concurrent edits by several people merge line by line. Engine code that writes such a file must use `ToCanonicalJsonText` (never `dump(2)`), Python tools must use `format_json.write_canonical`, and after hand/AI edits run `scripts/format.sh`. DevTools saves only the fields edited in the Inspector back into the loaded scene file (`SceneSerializer::PatchSceneFile`); a full `SaveSceneFile` rewrite is only for new scenes or a different save path.
12. **Local-Only Third-Party Assets (`content/models/local/`)**: Assets whose license forbids redistribution (e.g. official miHoYo MMD models) live only under the gitignored `content/models/local/<asset>/` with their original readme/license kept beside them. Scenes that use them go in the gitignored `content/scenes/local/<asset>/` (same `<asset>` name), so every scene sits under `scenes/` and DevTools lists them in a separate "Local only" group. Write every derived output (converted glTF/VRM, cooked `.passet`, scenes, screenshots, golden images) only to ignored paths (`content/models/local/`, `content/scenes/local/`, `content/cooked/`, `build/`), and never commit, upload, or reference them from committed scenes or golden tests. Tests or scripts that use them must detect missing files and skip (Catch2 `SKIP`) so CI and fresh clones pass without them.
13. **Game Projects Are Descriptor-Driven (`plana_project.json`)**: Every `samples/<name>/` or `games/<name>/` project ships a `plana_project.json` (schema in [cmake/PlanaGameProject.cmake](cmake/PlanaGameProject.cmake); `name` = directory name, `game_module` = `IGameModule::GetName()`) and a CMakeLists.txt that defines its `IGameModule` STATIC library and then calls `plana_add_game_project()`. Never hand-write a game `main()`, add a project to the top-level `CMakeLists.txt`, `cmake/VerifyModuleDag.cmake`, or `scripts/launcher.ps1`, or link a game module into the engine-only `plana` runner: the descriptor generates the executable (bare launch = window + default scene), the DAG check, `<bin>/projects.json`, and the launcher menu. Scenes whose interactions need game rules declare `"required_game_module"` in their header (every project's `default_scene` must) so the engine-only runner warns, the launcher routes them to the right executable, and DevTools "Load Scene" hands them off to it (reopening itself there; DevTools-only, never during gameplay or agent `scene.load`).
14. **No C-Style Casts**: Use named casts (`static_cast`, `reinterpret_cast`, `const_cast`, `std::bit_cast`) instead of `(T)Expr` or functional `T(Expr)` casts on built-in types; only the `(void)Expr` discard is allowed. Enforced by clang-tidy `google-readability-casting` (warnings-as-errors).
15. **`auto` Only When the Type Is Obvious**: Use `auto` only when the type is spelled on the right-hand side (`static_cast<T>`, `std::make_unique<T>`, `T{...}`), for iterators, lambdas, and structured bindings. Always spell numeric and math types (`f32`/`f64`, integer widths, glm vectors/matrices/quaternions) and non-obvious function return types: code is read as text by AI agents, and a silent `float`→`double` or `i32`→`i64` deduction change is a determinism bug. Enforced by the query-based clang-tidy check `custom-explicit-numeric-type` ([cmake/ClangTidyCustomChecks.yaml](cmake/ClangTidyCustomChecks.yaml); runs only where clang-tidy supports `--experimental-custom-checks`).
