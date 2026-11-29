#pragma once

#include <array>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <vector>

#include "plana/core/JobSystem.h"
#include "plana/core/Memory.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/platform/Platform.h"
#include "plana/render/Renderer.h"

namespace plana::runtime {

enum class RuntimeMode : u8 {
    Headless = 0,
    Window = 1,
};

enum class GraphicsMode : u8 {
    // Headless: simulation-only unless explicitly Enabled.
    // Window: enables Vulkan 1.3 + Swapchain automatically when a capable GPU/ICD is present.
    Auto = 0,
    Enabled = 1,
    Disabled = 2,
};

// Explicit update pipeline stages matching ARCHITECTURE.md §3.3:
// Input -> PrePhysics -> Physics -> TransformSync -> PostPhysics -> Anim -> RenderSync -> Render
enum class FrameStage : u8 {
    Input = 0,
    PrePhysics = 1,
    Physics = 2,
    TransformSync = 3,
    PostPhysics = 4,
    Anim = 5,
    RenderSync = 6,
    Render = 7,
    Count = 8,
};

struct FrameContext {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSeconds = 1.0 / 60.0;
    f64 FrameDeltaSeconds = 0.0;
    f64 InterpolationAlpha = 0.0;
    u64 RandomSeed = 0;
    platform::InputFrame Input{};
};

struct RuntimeConfig {
    RuntimeMode Mode = RuntimeMode::Headless;
    GraphicsMode Graphics = GraphicsMode::Auto;
    bool EnableGpuValidation = true;
    bool EnableVSync = true;
    render::DemoSceneKind DemoScene = render::DemoSceneKind::RotatingCube;
    platform::WindowDesc Window{};
    f64 FixedTimestepSeconds = 1.0 / 60.0;
    u64 RandomSeed = 0x504C414E415F4D30ULL;
    u32 WorkerThreads = 0;
    usize FrameArenaBytes = 4ULL * 1024ULL * 1024ULL;
    u64 MaxFrames = 0;
    bool DeterministicClock = true;
};

struct RuntimeStats {
    u64 FramesExecuted = 0;
    u64 SimTicksExecuted = 0;
    f64 TotalWallTimeMs = 0.0;
    f64 AvgFrameTimeMs = 0.0;
    f64 MaxFrameTimeMs = 0.0;
    usize PeakFrameArenaBytes = 0;
};

using StageCallback =
    std::function<void(const FrameContext&, core::JobSystem&, core::LinearAllocator&)>;

class Runtime {
public:
    Runtime();
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    bool Initialize(const RuntimeConfig& InConfig);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept { return Initialized; }
    [[nodiscard]] bool IsGraphicsActive() const noexcept;

    void RegisterStageCallback(FrameStage Stage, StageCallback Callback);

    // Executes a single frame (returns false if uninitialized or quit was requested).
    bool StepFrame();

    // Steps up to `FrameCount` frames deterministically. Returns actual frames executed.
    u64 StepFrames(u64 FrameCount);

    // Runs until quit is requested or `Config.MaxFrames` is reached.
    RuntimeStats Run();

    [[nodiscard]] core::JobSystem& GetJobSystem() noexcept { return Jobs; }
    [[nodiscard]] const core::JobSystem& GetJobSystem() const noexcept { return Jobs; }

    [[nodiscard]] platform::Platform& GetPlatform() noexcept { return PlatformLayer; }
    [[nodiscard]] const platform::Platform& GetPlatform() const noexcept { return PlatformLayer; }

    [[nodiscard]] render::Renderer* GetRenderer() noexcept { return RendererLayer.get(); }
    [[nodiscard]] const render::Renderer* GetRenderer() const noexcept {
        return RendererLayer.get();
    }

    [[nodiscard]] core::LinearAllocator& GetFrameAllocator() noexcept { return *FrameAllocator; }
    [[nodiscard]] const RuntimeConfig& GetConfig() const noexcept { return Config; }
    [[nodiscard]] const RuntimeStats& GetStats() const noexcept { return Stats; }

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    void InvokeStage(FrameStage Stage, const FrameContext& Context);

    RuntimeConfig Config{};
    RuntimeStats Stats{};
    core::JobSystem Jobs;
    platform::Platform PlatformLayer;
    std::unique_ptr<render::Renderer> RendererLayer;
    std::unique_ptr<core::LinearAllocator> FrameAllocator;
    core::FixedTimestepStepper Stepper;
    core::Timer WallTimer;
    core::Timer FrameTimer;

    std::array<std::vector<StageCallback>, static_cast<usize>(FrameStage::Count)> StageCallbacks{};
    bool Initialized = false;
};

}  // namespace plana::runtime
