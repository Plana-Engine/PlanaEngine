#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <cstdio>
#include <nlohmann/json.hpp>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"

namespace plana::runtime {

Runtime::Runtime() = default;

Runtime::~Runtime() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Runtime] Exception during destructor Shutdown\n", stderr);
    }
}

bool Runtime::Initialize(const RuntimeConfig& InConfig) {
    if (Initialized) {
        return true;
    }

    if (InConfig.FixedTimestepSeconds <= 0.0) {
        PLANA_LOG_ERROR("Runtime", "Invalid FixedTimestepSeconds: {}",
                        InConfig.FixedTimestepSeconds);
        return false;
    }

    Config = InConfig;
    Stats = RuntimeStats{};
    for (auto& CallbackList : StageCallbacks) {
        CallbackList.clear();
    }

    const usize ArenaBytes = std::max<usize>(Config.FrameArenaBytes, 4096);
    FrameAllocator = std::make_unique<core::LinearAllocator>(ArenaBytes);

    const bool WantWindowGraphics =
        (Config.Mode == RuntimeMode::Window) && (Config.Graphics != GraphicsMode::Disabled);
    const bool WantHeadlessGraphics =
        (Config.Mode == RuntimeMode::Headless) && (Config.Graphics == GraphicsMode::Enabled);
    const bool AttemptGraphics = WantWindowGraphics || WantHeadlessGraphics;
    const bool RequireGraphics = (Config.Graphics == GraphicsMode::Enabled);

    platform::PlatformConfig PlatformCfg{};
    PlatformCfg.Mode = (Config.Mode == RuntimeMode::Headless) ? platform::PlatformMode::Headless
                                                              : platform::PlatformMode::Window;
    PlatformCfg.Window = Config.Window;
    if (WantWindowGraphics) {
        PlatformCfg.Window.VulkanSurface = true;
    }

    if (!PlatformLayer.Initialize(PlatformCfg)) {
        FrameAllocator.reset();
        return false;
    }

    if (AttemptGraphics) {
        auto CandidateRenderer = std::make_unique<render::Renderer>();
        render::RendererConfig RenderCfg{};
        RenderCfg.Width = PlatformLayer.GetWindowWidth();
        RenderCfg.Height = PlatformLayer.GetWindowHeight();
        RenderCfg.EnableValidation = Config.EnableGpuValidation;
        RenderCfg.EnableSwapchain = (Config.Mode == RuntimeMode::Window);
        RenderCfg.EnableVSync = Config.EnableVSync;
        RenderCfg.DemoScene = Config.DemoScene;
        RenderCfg.TargetPlatform = &PlatformLayer;

        if (CandidateRenderer->Initialize(RenderCfg)) {
            RendererLayer = std::move(CandidateRenderer);
        } else if (RequireGraphics) {
            PLANA_LOG_ERROR("Runtime", "Required Vulkan 1.3 Renderer failed to initialize");
            PlatformLayer.Shutdown();
            FrameAllocator.reset();
            return false;
        } else {
            PLANA_LOG_WARN("Runtime",
                           "Vulkan 1.3 Renderer unavailable; continuing without GPU rendering");
        }
    }

    Jobs.Initialize(Config.WorkerThreads);
    Stepper = core::FixedTimestepStepper(Config.FixedTimestepSeconds);
    Stepper.Reset();
    WallTimer.Reset();
    FrameTimer.Reset();

    Initialized = true;
    PLANA_LOG_INFO(
        "Runtime",
        "Initialized Runtime (mode={}, graphics={}, workers={}, dt={:.4f}s, seed=0x{:X})",
        Config.Mode == RuntimeMode::Headless ? "Headless" : "Window", IsGraphicsActive(),
        Jobs.GetWorkerCount(), Config.FixedTimestepSeconds, Config.RandomSeed);
    return true;
}

void Runtime::Shutdown() {
    if (!Initialized) {
        return;
    }

    Jobs.Shutdown();
    if (RendererLayer) {
        RendererLayer->Shutdown();
        RendererLayer.reset();
    }
    PlatformLayer.Shutdown();
    if (FrameAllocator) {
        Stats.PeakFrameArenaBytes =
            std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());
        FrameAllocator.reset();
    }
    for (auto& CallbackList : StageCallbacks) {
        CallbackList.clear();
    }

    Initialized = false;
    PLANA_LOG_INFO("Runtime", "Shutdown complete ({} frames, {} sim ticks)", Stats.FramesExecuted,
                   Stats.SimTicksExecuted);
}

bool Runtime::IsGraphicsActive() const noexcept {
    return RendererLayer != nullptr && RendererLayer->IsInitialized();
}

void Runtime::RegisterStageCallback(FrameStage Stage, StageCallback Callback) {
    const auto StageIndex = static_cast<usize>(Stage);
    PLANA_ASSERT(StageIndex < StageCallbacks.size(), "Invalid FrameStage index");
    if (StageIndex < StageCallbacks.size() && Callback) {
        StageCallbacks[StageIndex].push_back(std::move(Callback));
    }
}

bool Runtime::StepFrame() {
    if (!Initialized || PlatformLayer.ShouldQuit()) {
        return false;
    }

    core::Timer StepWallTimer;
    FrameAllocator->Reset();

    const f64 MeasuredDt = FrameTimer.LapSeconds();
    const bool UseDeterministicDt =
        Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
    const f64 FrameDt = UseDeterministicDt ? Config.FixedTimestepSeconds : MeasuredDt;

    const u64 CurrentFrame = Stats.FramesExecuted;
    const platform::InputFrame Input =
        PlatformLayer.PollEvents(Stats.SimTicksExecuted, static_cast<f32>(FrameDt));

    if (Input.QuitRequested) {
        return false;
    }

    FrameContext Context{
        .FrameIndex = CurrentFrame,
        .SimTick = Stats.SimTicksExecuted,
        .FixedDeltaSeconds = Config.FixedTimestepSeconds,
        .FrameDeltaSeconds = FrameDt,
        .InterpolationAlpha = 0.0,
        .RandomSeed = Config.RandomSeed,
        .Input = Input,
    };

    // 1. Input stage
    InvokeStage(FrameStage::Input, Context);

    // 2. Fixed-timestep simulation pipeline
    const core::FixedStepResult StepRes = Stepper.Advance(FrameDt);
    for (u32 TickOffset = 0; TickOffset < StepRes.Ticks; ++TickOffset) {
        Context.SimTick = Stats.SimTicksExecuted;
        Context.Input.Tick = Context.SimTick;
        Context.Input.DeltaSeconds = static_cast<f32>(Config.FixedTimestepSeconds);

        InvokeStage(FrameStage::PrePhysics, Context);
        InvokeStage(FrameStage::Physics, Context);
        InvokeStage(FrameStage::TransformSync, Context);
        InvokeStage(FrameStage::PostPhysics, Context);
        InvokeStage(FrameStage::Anim, Context);

        // Subsequent sub-ticks within the same frame clear single-edge transitions.
        Context.Input.PressedMask = 0;
        Context.Input.ReleasedMask = 0;
        ++Stats.SimTicksExecuted;
    }

    // 3. Render extraction & submission pipeline
    Context.SimTick = Stats.SimTicksExecuted;
    Context.InterpolationAlpha = StepRes.Alpha;
    if (IsGraphicsActive()) {
        RendererLayer->SyncDemoScene(Context.FrameIndex, Context.SimTick,
                                     Config.FixedTimestepSeconds);
    }
    InvokeStage(FrameStage::RenderSync, Context);

    InvokeStage(FrameStage::Render, Context);
    if (IsGraphicsActive()) {
        if (!RendererLayer->RenderFrame(false)) {
            PLANA_LOG_ERROR("Runtime", "Renderer::RenderFrame failed on frame {}", CurrentFrame);
            return false;
        }
    }

    const f64 FrameWallMs = StepWallTimer.ElapsedMillis();
    ++Stats.FramesExecuted;
    Stats.TotalWallTimeMs += FrameWallMs;
    Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
    Stats.AvgFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.FramesExecuted);
    Stats.PeakFrameArenaBytes = std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());

    return !PlatformLayer.ShouldQuit();
}

u64 Runtime::StepFrames(u64 FrameCount) {
    u64 Executed = 0;
    for (u64 Index = 0; Index < FrameCount; ++Index) {
        if (!StepFrame()) {
            break;
        }
        ++Executed;
    }
    return Executed;
}

RuntimeStats Runtime::Run() {
    if (!Initialized) {
        return Stats;
    }

    while (!PlatformLayer.ShouldQuit()) {
        if (Config.MaxFrames > 0 && Stats.FramesExecuted >= Config.MaxFrames) {
            break;
        }
        if (!StepFrame()) {
            break;
        }
    }

    return Stats;
}

nlohmann::json Runtime::Inspect() const {
    nlohmann::json Json{
        {"subsystem", "plana::runtime::Runtime"},
        {"initialized", Initialized},
        {"mode", Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"graphics_active", IsGraphicsActive()},
        {"fixed_timestep_seconds", Config.FixedTimestepSeconds},
        {"random_seed", Config.RandomSeed},
        {"stats",
         {
             {"frames_executed", Stats.FramesExecuted},
             {"sim_ticks_executed", Stats.SimTicksExecuted},
             {"total_wall_time_ms", Stats.TotalWallTimeMs},
             {"avg_frame_time_ms", Stats.AvgFrameTimeMs},
             {"max_frame_time_ms", Stats.MaxFrameTimeMs},
             {"peak_frame_arena_bytes", Stats.PeakFrameArenaBytes},
         }},
        {"job_system", Jobs.Inspect()},
        {"platform", PlatformLayer.Inspect()},
    };

    if (RendererLayer != nullptr) {
        Json["renderer"] = RendererLayer->Inspect();
    }
    return Json;
}

void Runtime::InvokeStage(FrameStage Stage, const FrameContext& Context) {
    const auto StageIndex = static_cast<usize>(Stage);
    for (const auto& Callback : StageCallbacks[StageIndex]) {
        Callback(Context, Jobs, *FrameAllocator);
    }
}

}  // namespace plana::runtime
