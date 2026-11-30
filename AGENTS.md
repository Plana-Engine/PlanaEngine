# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is an **AI-First AAA Open-World Game Engine** built with C++20, CMake + Ninja, vcpkg Manifest Mode, SDL3, Vulkan 1.3, VMA, and Slang.

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) before making architectural changes.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build with SDL3 window + Dear ImGui editor + offline cooker + headless + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Release build + 1080p PBR/CSM/IBL benchmark (>= 60 FPS gate)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m3.ps1

# Pure headless build (no SDL3 / ImGui / GUI dependency) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Interactive human developer launcher + live log window (AI agents: pass -NonInteractive)
.\run_plana.bat -NonInteractive
```

### Cross-Platform CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset headless-debug
cmake --workflow --preset windows-debug
cmake --workflow --preset windows-release
```

### Run Asset Cooker, Headless PBR, Editor, MCP & Visual Golden Diff Directly
```powershell
# Cook glTF 2.0 (.gltf/.glb) into Content-Addressed .passet containers + asset_manifest.json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix pbr_test_kit --json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/character_mannequin/character_mannequin.gltf --output content/cooked --prefix character_mannequin --json

# Headless CLI, PBR / Vehicle Sandbox Golden Diff, MCP stdio, and Docked Dear ImGui Editor
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m3_pbr_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m3_gltf_pbr_csm_320x240.png
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m4_vehicle_sandbox.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m4_vehicle_sandbox_320x240.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --editor --scene scenes/m4_vehicle_sandbox.scene.json --agent-port 19777
.\build\windows-debug\bin\plana_editor.exe --scene scenes/m4_vehicle_sandbox.scene.json
```

### Formatting (clang-format 22.1.3, enforced in CI and by CTest `plana_coding_style_check`)
Install: Visual Studio "C++ Clang tools for Windows" component (bundles 22.1.3) or `pip install clang-format==22.1.3`. Other major versions format differently: the CTest check skips the format part with a warning, and the scripts warn.
```bash
scripts/format.sh            # format all tracked C++ files in place (Windows: scripts/format.ps1)
scripts/format.sh --check    # CI gate; exits non-zero on any unformatted file
git config core.hooksPath .githooks   # optional: pre-commit check of staged C++ files
```

### Run Specific Catch2 Tests
```powershell
.\build\windows-debug\bin\plana_tests.exe "[jobs][stress]"
.\build\windows-debug\bin\plana_tests.exe "[asset][cooker]"
.\build\windows-debug\bin\plana_tests.exe "[rhi][m3]"
.\build\windows-debug\bin\plana_tests.exe "[render][pbr][golden]"
.\build\windows-debug\bin\plana_tests.exe "[physics][m4]"
.\build\windows-debug\bin\plana_tests.exe "[determinism][m4]"
.\build\windows-debug\bin\plana_tests.exe "[editor][m3]"
.\build\windows-debug\bin\plana_tests.exe "[world]"
.\build\windows-debug\bin\plana_tests.exe "[agent]"
```

---

## 2. Module Dependency Rules (Strict DAG)

Circular dependencies between `engine/*` targets are strictly forbidden and enforced by CMake:

- `plana::core` (`engine/core`): Types, Logger, Assertions, Timers, Tracy `Profiler` wrapper (`PLANA_ENABLE_TRACY`), overflow-safe Linear & occupancy-bitset Pool Allocators, GLM Math (`WorldPos64`), Work-Stealing `JobSystem`, 128-bit `Uuid`, transactional C++20 `Reflection` (`TypeDescriptor`, `PatchFromJson`, JSON Schema). Depends on **no** other engine modules.
- `plana::platform` (`engine/platform`): Deterministic `InputFrame`, declarative JSON `InputActionMap` (`OnFoot`/`Vehicle`/`Ui`/`FreeCam` contexts + radial/axial gamepad deadzones & power curves), Headless backend, conditional SDL3 Window + Gamepad backend (`PLANA_HEADLESS_ONLY`), UTF-8 sandboxed thread-safe `VirtualFileSystem` (VFS `ReadRange`, atomic writes), frame-synchronous `FileWatcher`. Depends only on `plana::core` (and `SDL3::SDL3` privately when `PLANA_HEADLESS_ONLY=OFF`).
- `plana::asset` (`engine/asset`): CPU-only async runtime asset loader (`AssetManager`, `ReadChunkAsync`, in-flight request deduplication), RAII `AssetLease` + reference-counted Mesh/Texture/Material/Skeleton/Animation cache, and bounds-validated Content-Addressed `.passet` binary container format (`AssetFormat`, including M4 `SkinnedVertexBinary`/Skeleton/Animation chunks & reserved M7 `.paudio` headers). Depends only on `plana::core`, `plana::platform` (**never** depends on `plana::rhi`).
- `plana::rhi` (`engine/rhi`): Thin Vulkan 1.3 RHI (`Device`, `CommandList`, `ShaderCompiler`), Dynamic Rendering, Synchronization2 (mip/layer subresource barriers), Bindless Descriptor Indexing + Free-List reclamation, Timeline Semaphore Deferred Deletion Queue, Compute (`Dispatch`), Indirect Draw (`DrawIndexedIndirectCount` + `ResourceState::IndirectArgument`), Buffer Device Address, VMA, HDR/Cubemap/2D-Array/Mipmap subresource views, PCF comparison samplers, Slang → SPIR-V + Reflection, GPU Timestamp Queries, Headless Swapchain-less + UNORM-preferred SDL3 Swapchain. Depends on `plana::core`, `plana::platform` (Vulkan/VMA/Volk/Slang/SDL3 headers strictly isolated in `.cpp`).
- `plana::render` (`engine/render`): Declarative `RenderGraph` v2 (`(Texture, Mip, Layer)` subresource attachment views & automatic Sync2 barrier synthesis/merging, topological scheduling, dead-pass culling), block-coalescing unified-arena `GpuAssetCache` (including `SkinVertexBuffer`), Camera-Relative `float32` views (`CameraData`, `RenderScene`), GPU-Driven Frustum Culling (`CullInstances.slang`), 4-weight GPU Linear Blend Skinning across Bindless PBR (`LitPBR`/`Unlit`/`Toon`), Split-Sum IBL baker, rotation-invariant texel-snapped 4-cascade CSM, TAA velocity, and `SelectionOutline` (`SelectionOutline.slang`), HDR Auto-Exposure, Tone Mapping (`ACES`/`AgX`/`Neutral`), `FXAA`/`TAA`, `DebugLinePass`, `OverlayDrawList` (`Overlay2D.slang`), PNG I/O & SSIM/RMSE `GoldenImage`. Depends on `plana::core`, `plana::asset`, `plana::rhi` (**never** depends on `plana::world`, `plana::physics`, or `plana::anim`).
- `plana::world` (`engine/world`): Instance-owned paged Sparse-Set ECS (`World`, generational `EntityId` preserved across `Clear()`, RAII `WorldLifecycleSubscription`), `WorldPos64` `TransformComponent`, procedural/`StaticMesh`/`Environment`/camera/light/kinematic components, GPU-independent `DebugDrawBuffer`, transactional `.scene.json` `SceneSerializer` (diff-friendly save + non-destructive live reload), declarative `TuningStore`. Depends on `plana::core`, `plana::platform`.
- `plana::physics` (`engine/physics`): Instance-owned Jolt Physics 5.7+ `PhysicsWorld` compiled with **`JPH_DOUBLE_PRECISION`** (`WorldPos64` alignment, `<Jolt/...>` strictly isolated in `.cpp`), `JoltJobSystemAdapter` sharing `plana::core::JobSystem`, `SurfaceType`/`SurfaceMaterialTable`, `RigidBodyComponent`/`ColliderComponent` (including CPU mesh colliders), Raycast & Sphere/Capsule Sweeps, 4-wheel `VehicleComponent` + `VehicleTuningStore` (suspension, auto-gearbox, speed-sensitive steering, handbrake drift, surface tire grip), and `CharacterControllerComponent` + `CharacterTuningStore` (`JPH::CharacterVirtual` locomotion + vehicle enter/exit state machine). Depends on `plana::core`, `plana::asset`, `plana::world` (and `Jolt::Jolt` privately).
- `plana::anim` (`engine/anim`): Instance-owned CPU-only `AnimationSystem` (`SkeletalMeshComponent`, `AnimatorComponent`), keyframe sampling, 1D locomotion blend (`Idle`/`Walk`/`Run`), posture crossfading (`SitDriving`/`Jumping`), and analytic `SolveTwoBoneIk`. Depends on `plana::core`, `plana::asset`, `plana::world` (**never** depends on `plana::rhi` or `plana::render`).
- `plana::runtime` (`engine/runtime`): Composition root owning `JobSystem`, `VirtualFileSystem`, `AssetManager`, `World`, `InputActionMap`, `PhysicsWorld`, `AnimationSystem`, `CameraRigSystem` (3rd-person spring-arm sphere-sweep wall avoidance & speed-FOV), `TuningStore`, and `Renderer`; fixed-timestep loop; explicit 8-stage frame pipeline (`Input -> PrePhysics -> Physics -> TransformSync -> PostPhysics -> Anim -> RenderSync -> Render`); `World` + `AnimationSystem` -> `RenderScene` extraction; live hot-reload polling; CPU+GPU `PerfSnapshot`. Depends on `plana::core`, `plana::platform`, `plana::asset`, `plana::render`, `plana::world`, `plana::physics`, `plana::anim` (**never** depends on `plana::agent` or `plana::editor`).
- `plana::agent` (`engine/agent`): JSON-RPC 2.0 `AgentDispatcher` (including multi-domain `tuning.get`/`tuning.patch` and `sim.step` `repeat`), loopback TCP `AgentIpcServer`/`AgentIpcClient` (port injected via `RuntimeConfig`), standard `McpServerBridge` (`stdio` + remote attach). Depends on `plana::runtime` (and `ws2_32` privately on Windows).
- `tools/cooker` (`plana::cooker_lib`, `plana_cooker`): Offline glTF 2.0 (`fastgltf` + `stb` + `meshoptimizer`) Content-Addressed `.passet` cooker preserving `COLOR_0`/`TEXCOORD_1`, `JOINTS_0`/`WEIGHTS_0`, skeletons, and animation clips, and generating LODs/mipmaps. Depends on `plana::core`, `plana::platform`, `plana::asset`.
- `tools/editor` (`plana::editor`, `plana_editor`): Docked Dear ImGui viewport & reflection-driven component/tuning inspector composited exclusively through `OverlayDrawList` + Bindless textures (excluded when `PLANA_HEADLESS_ONLY=ON`). Depends on `plana::runtime`, `plana::agent`.
- `plana::cli` (`tools/cli`): Executable (`plana`) and CLI runner (`plana::cli_lib`). Depends on `plana::runtime`, `plana::agent` (and `plana::editor` privately when `PLANA_HEADLESS_ONLY=OFF`).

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
5. **Data-Driven Live Tuning & Engine/Game Separation**:
   - Never hardcode gameplay/physics tuning or balance constants (vehicle handling, character speeds, mission timers) in `.cpp` files; expose them via declarative JSON configs supporting zero-restart hot-reload.
   - Keep `engine/*` (`plana::gameplay`, etc.) genre-agnostic and statically linked (`STATIC`); place title-specific game rules in separate `games/` or `samples/` targets implementing `IGameModule` (`games/* -> engine/*`), relying on JSON/Slang live reload for data/shaders and snapshot restore for fast C++ restarts.
6. **Instance-Owned Subsystems (No Singletons for Simulation/Runtime)**:
   - Keep `Runtime`, `World`, `AssetManager`, `Physics`, `Net`, `EditorSession`, and `Agent` instance-owned (no global singletons) and inject instance ports/IDs via `RuntimeConfig` so single-PC multi-instance multiplayer debugging and deterministic tests work cleanly. Process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) is an explicit exception.
7. **Closed-Loop Verification**: Every new feature or bugfix must include automated Catch2 tests in `tests/` and compile cleanly with warnings-as-errors (`/W4 /WX` on MSVC, `-Wall -Wextra -Wpedantic -Werror` on Clang/GCC), `clang-format`, and `clang-tidy`.
9. **Formatting Is Mechanical**: Run `scripts/format.sh` (or `scripts/format.ps1`) before committing C++ changes; never hand-format code. The style (`.clang-format`, clang-format 22.1.3, checked in CI) is tuned for line-local diffs: 120 columns; calls/declarations stay on one line while they fit, otherwise every parameter/argument goes on its own line with the closing paren on its own line; constructor initializers are always one per line (leading comma); no column alignment of any kind (indents are always multiples of 4); no single-line function/lambda/`if`/loop bodies except empty ones; braces are always inserted; a `template<>` header is always on its own line. Pure reformatting commits go in `.git-blame-ignore-revs`.
8. **Single Source of Truth**: Keep [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) directly up to date when architectural boundaries or milestone plans evolve.
