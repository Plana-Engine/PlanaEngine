# AGENTS.md — PlanaEngine AI Agent Engineering Guide

PlanaEngine is an **AI-First AAA Open-World Game Engine** built with C++20, CMake + Ninja, vcpkg Manifest Mode, SDL3, Vulkan 1.3, VMA, and Slang.

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) before making architectural changes.

---

## 1. Quick Commands (Configure → Build → Test)

### Windows (PowerShell — Auto-loads VS x64 Dev Shell)
```powershell
# Full build with SDL3 window support + headless + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Pure headless build (no SDL3 / GUI dependency) + tests
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug
```

### Cross-Platform CMake Workflow (Inside Developer Shell / Linux)
```bash
cmake --workflow --preset headless-debug
cmake --workflow --preset windows-debug
```

### Run Headless CLI & Visual Golden Diff Directly
```powershell
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --headless --scene cube --frames 10 --width 320 --height 240 --golden tests/golden/rotating_cube_tick10_320x240.png --capture build/capture.png
.\build\windows-debug\bin\plana.exe --window --scene cube
```

### Run Specific Catch2 Tests
```powershell
.\build\windows-debug\bin\plana_tests.exe "[jobs][stress]"
.\build\windows-debug\bin\plana_tests.exe "[rhi][render][golden]"
```

---

## 2. Module Dependency Rules (Strict DAG)

Circular dependencies between `engine/*` targets are strictly forbidden and enforced by CMake:

- `plana::core` (`engine/core`): Types, Logger, Assertions, Timers, Linear/Pool Allocators, GLM Math (`WorldPos64`), Work-Stealing `JobSystem`. Depends on **no** other engine modules.
- `plana::platform` (`engine/platform`): Deterministic `InputFrame`, Headless backend, conditional SDL3 Window backend (`PLANA_HEADLESS_ONLY`). Depends only on `plana::core` (and `SDL3::SDL3` privately when `PLANA_HEADLESS_ONLY=OFF`).
- `plana::rhi` (`engine/rhi`): Thin Vulkan 1.3 RHI (`Device`, `CommandList`, `ShaderCompiler`), Dynamic Rendering, Synchronization2, Bindless Descriptor Indexing, Buffer Device Address, VMA, Slang → SPIR-V + Reflection, Headless Swapchain-less + SDL3 Swapchain. Depends on `plana::core`, `plana::platform` (Vulkan/VMA/Volk/Slang/SDL3 headers strictly isolated in `.cpp`).
- `plana::render` (`engine/render`): Declarative `RenderGraph` v1 (automatic Sync2 barrier synthesis, topological pass scheduling, dead-pass culling), Camera-Relative `float32` views (`CameraData`, `RenderScene`), Slang shaders (`engine/render/shaders`), PNG I/O & SSIM/RMSE `GoldenImage` verification. Depends on `plana::core`, `plana::rhi`.
- `plana::runtime` (`engine/runtime`): Composition root, fixed-timestep loop, explicit 8-stage frame pipeline (`Input -> PrePhysics -> Physics -> TransformSync -> PostPhysics -> Anim -> RenderSync -> Render`). Depends on `plana::core`, `plana::platform`, `plana::render`.
- `plana::cli` (`tools/cli`): Executable (`plana`) and CLI parser (`plana::cli_lib`). Depends on `plana::runtime`.

---

## 3. Coding & Architecture Guardrails

1. **No Prefix & Unified PascalCase Rule**:
   - Never prefix C++ classes, structs, enums, functions, or variables with `Plana`, `plana_`, or Hungarian prefixes (`F`, `E`, `b`).
   - **Namespaces & Directory Names**: `lower_case` (`plana::core`, `engine/core/include/plana/core/`) matching CMake targets (`plana::core`, `plana::runtime`).
   - **Source & Header Filenames**: `PascalCase` (`JobSystem.h`, `JobSystem.cpp`, `InputFrame.h`).
   - **Types / Enums / Enumerators / Functions / Methods / Variables / Parameters / Fields**: `PascalCase` (`JobSystem`, `Dispatch`, `ParallelFor`, `WorkerCount`, `DeltaSeconds`).
   - **Preprocessor Macros**: `PLANA_*` (`PLANA_ASSERT`, `PLANA_VERIFY`, `PLANA_LOG_INFO`).
2. **Header Isolation (< 10s Incremental Builds)**: Never `#include <Windows.h>`, `<SDL3/SDL.h>`, or `<vulkan/vulkan.h>` in public headers (`engine/*/include/**`). Isolate OS/SDK headers inside `.cpp` files via PIMPL or opaque handles.
3. **Headless & Determinism First**:
   - Every subsystem must compile and pass tests under both `PLANA_HEADLESS_ONLY=ON` and `PLANA_HEADLESS_ONLY=OFF`.
   - Gameplay and simulation consume `plana::platform::InputFrame` snapshots, never raw OS input events.
4. **Global Visibility (`Inspect()`)**: Major subsystems expose `nlohmann::json Inspect() const` so `plana::cli` and `plana::agent` (M2) can query live engine state.
5. **Data-Driven Live Tuning & Engine/Game Separation**:
   - Never hardcode gameplay/physics tuning or balance constants (vehicle handling, character speeds, mission timers) in `.cpp` files; expose them via declarative JSON configs supporting zero-restart hot-reload.
   - Keep `engine/*` (`plana::gameplay`, etc.) genre-agnostic and statically linked (`STATIC`); place title-specific game rules in separate `games/` or `samples/` targets implementing `IGameModule` (`games/* -> engine/*`), relying on JSON/Slang live reload for data/shaders and snapshot restore for fast C++ restarts.
6. **Instance-Owned Subsystems (No Singletons for Simulation/Runtime)**:
   - Keep `Runtime`, `World`, `Physics`, `Net`, and `Agent` instance-owned (no global singletons) and inject instance ports/IDs via `RuntimeConfig` so single-PC multi-instance multiplayer debugging and deterministic tests work cleanly. Process-global infrastructure (`Logger`, `Assert`, `volk`, ref-counted `SDL_Init`) is an explicit exception.
7. **Closed-Loop Verification**: Every new feature or bugfix must include automated Catch2 tests in `tests/` and compile cleanly with warnings-as-errors (`/W4 /WX` on MSVC, `-Wall -Wextra -Wpedantic -Werror` on Clang/GCC), `clang-format`, and `clang-tidy`.
8. **Single Source of Truth**: Keep [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) directly up to date when architectural boundaries or milestone plans evolve.
