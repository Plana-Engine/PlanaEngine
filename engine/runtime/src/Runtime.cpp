#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/rhi/Device.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

namespace {

render::RenderMeshKind ToRenderMeshKind(world::PrimitiveShape Shape) noexcept {
    switch (Shape) {
        case world::PrimitiveShape::Sphere:
            return render::RenderMeshKind::Sphere;
        case world::PrimitiveShape::Plane:
            return render::RenderMeshKind::Plane;
        case world::PrimitiveShape::Box:
        default:
            return render::RenderMeshKind::Box;
    }
}

}  // namespace

const char* FrameStageToString(FrameStage Stage) noexcept {
    switch (Stage) {
        case FrameStage::Input:
            return "Input";
        case FrameStage::PrePhysics:
            return "PrePhysics";
        case FrameStage::Physics:
            return "Physics";
        case FrameStage::TransformSync:
            return "TransformSync";
        case FrameStage::PostPhysics:
            return "PostPhysics";
        case FrameStage::Anim:
            return "Anim";
        case FrameStage::RenderSync:
            return "RenderSync";
        case FrameStage::Render:
            return "Render";
        case FrameStage::Count:
        default:
            return "Unknown";
    }
}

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
    BoundaryHooks.clear();
    InBoundaryHook = false;
    WatchedSceneLogicalPath.clear();
    WatchedTuningLogicalPath.clear();
    LastLoadedSceneText.clear();

    const usize ArenaBytes = std::max<usize>(Config.FrameArenaBytes, 4096);
    FrameAllocator = std::make_unique<core::LinearAllocator>(ArenaBytes);

    platform::VfsConfig VfsCfg{};
    VfsCfg.CustomContentRoot = Config.ContentRootDir;
    VfsCfg.AllowPhysicalPathFallback = true;
    if (!Vfs.Initialize(VfsCfg)) {
        FrameAllocator.reset();
        return false;
    }
    Watcher.Clear();

    ActiveWorld.Clear();
    ActiveWorld.SetDeterministicSeed(Config.RandomSeed);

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
        Vfs.Shutdown();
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
            Vfs.Shutdown();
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
    HotReloadPollTimer.Reset();
    AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    RightMouseLooking = false;

    Initialized = true;

    // Load optional declarative tuning config (or default config/engine_tuning.json if present).
    if (!Config.TuningConfigPath.empty()) {
        std::string TuningErr;
        if (!LoadTuning(Config.TuningConfigPath, TuningErr)) {
            PLANA_LOG_ERROR("Runtime", "Failed to load tuning config '{}': {}",
                            Config.TuningConfigPath, TuningErr);
            Shutdown();
            return false;
        }
    } else if (Vfs.Exists("config/engine_tuning.json")) {
        std::string IgnoredErr;
        (void)LoadTuning("config/engine_tuning.json", IgnoredErr);
    }

    // Load optional initial .scene.json if provided.
    if (!Config.InitialScenePath.empty()) {
        std::string SceneErr;
        if (!LoadScene(Config.InitialScenePath, SceneErr)) {
            PLANA_LOG_ERROR("Runtime", "Failed to load initial scene '{}': {}",
                            Config.InitialScenePath, SceneErr);
            Shutdown();
            return false;
        }
    }

    PLANA_LOG_INFO(
        "Runtime",
        "Initialized Runtime '{}' (mode={}, graphics={}, workers={}, dt={:.4f}s, seed=0x{:X})",
        Config.InstanceName, Config.Mode == RuntimeMode::Headless ? "Headless" : "Window",
        IsGraphicsActive(), Jobs.GetWorkerCount(), Config.FixedTimestepSeconds, Config.RandomSeed);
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
    ActiveWorld.Clear();
    Watcher.Clear();
    Vfs.Shutdown();
    PlatformLayer.Shutdown();
    if (FrameAllocator) {
        Stats.PeakFrameArenaBytes =
            std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());
        FrameAllocator.reset();
    }
    for (auto& CallbackList : StageCallbacks) {
        CallbackList.clear();
    }
    BoundaryHooks.clear();
    InBoundaryHook = false;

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

void Runtime::RegisterFrameBoundaryHook(FrameBoundaryHook Hook) {
    if (Hook) {
        BoundaryHooks.push_back(std::move(Hook));
    }
}

void Runtime::SetSceneMode(render::DemoSceneKind Kind) noexcept {
    Config.DemoScene = Kind;
    if (RendererLayer != nullptr) {
        RendererLayer->SetDemoScene(Kind);
    }
}

bool Runtime::LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::LoadSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    SetSceneMode(render::DemoSceneKind::WorldScene);
    if (!WatchedSceneLogicalPath.empty() && WatchedSceneLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
    }
    WatchedSceneLogicalPath = std::string(LogicalOrPhysicalPath);
    (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
    return true;
}

bool Runtime::SaveScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::SaveSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    if (Config.EnableHotReload && WatchedSceneLogicalPath == LogicalOrPhysicalPath) {
        (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
    return true;
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    if (!WatchedSceneLogicalPath.empty()) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
        WatchedSceneLogicalPath.clear();
    }
    ActiveWorld.Clear();
    ActiveWorld.SetSceneName(NewSceneName);
    SetSceneMode(render::DemoSceneKind::WorldScene);
}

bool Runtime::LoadTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.LoadFromFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    if (!WatchedTuningLogicalPath.empty() && WatchedTuningLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedTuningLogicalPath);
    }
    WatchedTuningLogicalPath = std::string(LogicalOrPhysicalPath);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

bool Runtime::SaveTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.SaveToFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }
    if (Config.EnableHotReload && WatchedTuningLogicalPath == LogicalOrPhysicalPath) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

u32 Runtime::PollHotReload() {
    if (!Config.EnableHotReload) {
        return 0;
    }

    const bool ForceHash = (Config.Mode == RuntimeMode::Headless);
    const std::vector<platform::WatchedFileEvent> Events = Watcher.PollChanges(ForceHash);
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Events) {
        const nlohmann::json Parsed = nlohmann::json::parse(Event.Content, nullptr, false, true);
        if (Parsed.is_discarded()) {
            PLANA_LOG_WARN("HotReload", "Ignored malformed JSON in '{}'", Event.LogicalPath);
            continue;
        }

        std::string Error;
        if (!WatchedSceneLogicalPath.empty() && Event.LogicalPath == WatchedSceneLogicalPath) {
            nlohmann::json PrevSceneJson;
            const nlohmann::json* PrevPtr = nullptr;
            if (!LastLoadedSceneText.empty()) {
                PrevSceneJson = nlohmann::json::parse(LastLoadedSceneText, nullptr, false, true);
                if (!PrevSceneJson.is_discarded()) {
                    PrevPtr = &PrevSceneJson;
                }
            }

            if (world::SceneSerializer::HotReloadFromJson(ActiveWorld, Parsed, Error, PrevPtr)) {
                LastLoadedSceneText = Event.Content;
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded scene '{}' (rev={})", Event.LogicalPath,
                               Event.Revision);
            } else {
                PLANA_LOG_WARN("HotReload", "Scene reload validation failed for '{}': {}",
                               Event.LogicalPath, Error);
            }
        } else if (!WatchedTuningLogicalPath.empty() &&
                   Event.LogicalPath == WatchedTuningLogicalPath) {
            if (Tuning.LoadFromJson(Parsed, Error)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded tuning '{}' (rev={})", Event.LogicalPath,
                               Event.Revision);
            } else {
                PLANA_LOG_WARN("HotReload", "Tuning reload validation failed for '{}': {}",
                               Event.LogicalPath, Error);
            }
        }
    }
    return Reloaded;
}

render::RenderScene Runtime::BuildWorldRenderScene(bool AgeDebugPrimitives) {
    ActiveWorld.SyncTransforms();

    render::RenderScene Scene{};
    Scene.FrameIndex = Stats.FramesExecuted;
    Scene.SimTick = Stats.SimTicksExecuted;

    if (RendererLayer != nullptr && RendererLayer->GetTargetHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(RendererLayer->GetTargetWidth()) /
                                   static_cast<f32>(RendererLayer->GetTargetHeight());
    } else if (PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(PlatformLayer.GetWindowWidth()) /
                                   static_cast<f32>(PlatformLayer.GetWindowHeight());
    }

    bool FoundPrimaryCamera = false;
    bool FoundAnyCamera = false;
    ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const world::TransformComponent& Trans,
            const world::CameraComponent& Cam) {
            if (FoundPrimaryCamera) {
                return;
            }
            if (Cam.Primary || !FoundAnyCamera) {
                Scene.Camera.WorldOrigin = Trans.Position;
                Scene.Camera.Forward = Trans.GetForward();
                Scene.Camera.Up = Trans.GetUp();
                Scene.Camera.FovYRadians = glm::radians(std::clamp(Cam.FovYDegrees, 5.0f, 150.0f));
                Scene.Camera.NearPlane = std::max(0.01f, Cam.NearPlane);
                Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Cam.FarPlane);
                FoundAnyCamera = true;
                if (Cam.Primary) {
                    FoundPrimaryCamera = true;
                }
            }
        });

    bool FoundSun = false;
    ActiveWorld.EachDeterministic<world::DirectionalLightComponent>(
        [&](world::EntityId /*Entity*/, const world::DirectionalLightComponent& Light) {
            if (!FoundSun && glm::dot(Light.SunDirection, Light.SunDirection) > 1e-8f) {
                Scene.SunDirection = glm::normalize(Light.SunDirection);
                FoundSun = true;
            }
        });

    ActiveWorld.EachDeterministic<world::TransformComponent, world::ProceduralMeshComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans,
            const world::ProceduralMeshComponent& Mesh) {
            if (!Mesh.Visible) {
                return;
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.MeshKind = ToRenderMeshKind(Mesh.Shape);
            Obj.WorldPosition = Trans.Position;
            Obj.Rotation = Trans.Rotation;
            Obj.Scale = Trans.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.UseBindlessChecker = Mesh.UseCheckerTexture;
            Scene.Objects.push_back(Obj);

            if (Mesh.WireframeDebug) {
                world::DebugDrawBuffer TempWire;
                TempWire.AddWireBox(Trans.Position, Trans.Scale * 0.5f, Trans.Rotation,
                                    core::Vec4{1.0f, 0.90f, 0.20f, 1.0f}, true, 1);
                for (const world::DebugLineCommand& Cmd : TempWire.GetLines()) {
                    Scene.DebugLines.push_back(render::DebugLineSegment{
                        .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                        .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                        .Color = Cmd.Color,
                        .DepthTest = Cmd.DepthTest,
                    });
                }
            }
        });

    if (Tuning.GetEngineParams().DrawWorldOriginAxes && !Scene.Objects.empty()) {
        world::DebugDrawBuffer TempAxes;
        TempAxes.AddWorldAxes(core::WorldPos64{0.0, 0.05, 0.0}, 1.5f, true, 1);
        for (const world::DebugLineCommand& Cmd : TempAxes.GetLines()) {
            Scene.DebugLines.push_back(render::DebugLineSegment{
                .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                .Color = Cmd.Color,
                .DepthTest = Cmd.DepthTest,
            });
        }
    }

    const auto RawDebugLines = ActiveWorld.GetDebugDraw().GetLines();
    Scene.DebugLines.reserve(RawDebugLines.size());
    for (const world::DebugLineCommand& Cmd : RawDebugLines) {
        Scene.DebugLines.push_back(render::DebugLineSegment{
            .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
            .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
            .Color = Cmd.Color,
            .DepthTest = Cmd.DepthTest,
        });
    }

    if (AgeDebugPrimitives) {
        ActiveWorld.GetDebugDraw().EndFrame();
    }
    return Scene;
}

bool Runtime::RenderAndCaptureOffscreen(render::ImageRgba8& OutImage) {
    if (!IsGraphicsActive()) {
        return false;
    }

    if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
        RendererLayer->SetRenderScene(BuildWorldRenderScene(false));
    }
    if (!RendererLayer->RenderFrame(true)) {
        return false;
    }
    return RendererLayer->CaptureOffscreenImage(OutImage);
}

bool Runtime::StepFrame() {
    if (!Initialized || PlatformLayer.ShouldQuit()) {
        return false;
    }

    if (!InBoundaryHook && !BoundaryHooks.empty()) {
        InBoundaryHook = true;
        for (const auto& Hook : BoundaryHooks) {
            Hook();
        }
        InBoundaryHook = false;
        if (PlatformLayer.ShouldQuit()) {
            return false;
        }
    }

    core::Timer StepWallTimer;
    FrameAllocator->Reset();

    const f64 MeasuredDt = FrameTimer.LapSeconds();
    const bool UseDeterministicDt =
        Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
    const f64 FrameDt = UseDeterministicDt ? Config.FixedTimestepSeconds : MeasuredDt;

    const u64 CurrentFrame = Stats.FramesExecuted;
    std::array<f64, static_cast<usize>(FrameStage::Count)> CurrentStageMs{};

    // 1. Input & Live Hot-Reload stage (poll immediately in Headless, every 100ms in Window)
    core::Timer StageTimer;
    if (Config.Mode == RuntimeMode::Headless || HotReloadPollTimer.ElapsedMillis() >= 100.0) {
        HotReloadPollTimer.Reset();
        (void)PollHotReload();
    }
    const platform::InputFrame Input =
        PlatformLayer.PollEvents(Stats.SimTicksExecuted, static_cast<f32>(FrameDt));
    if (Input.QuitRequested) {
        return false;
    }

    if (Input.IsDown(platform::InputButton::SecondaryAction)) {
        AccumulatedLookDelta += Input.LookDelta;
        RightMouseLooking = true;
    } else {
        AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        RightMouseLooking = false;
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

    InvokeStage(FrameStage::Input, Context);
    CurrentStageMs[static_cast<usize>(FrameStage::Input)] += StageTimer.LapSeconds() * 1000.0;

    // 2. Fixed-timestep simulation pipeline
    const core::FixedStepResult StepRes = Stepper.Advance(FrameDt);
    const f64 SimSpeed = Tuning.GetEngineParams().SimulationSpeedScale;

    for (u32 TickOffset = 0; TickOffset < StepRes.Ticks; ++TickOffset) {
        Context.SimTick = Stats.SimTicksExecuted;
        Context.Input.Tick = Context.SimTick;
        Context.Input.DeltaSeconds = static_cast<f32>(Config.FixedTimestepSeconds);

        StageTimer.Reset();
        if (TickOffset == 0 && RightMouseLooking) {
            Context.Input.LookDelta = AccumulatedLookDelta;
            AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        } else {
            Context.Input.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        ApplyFreeCameraInput(Context.Input, Config.FixedTimestepSeconds);
        InvokeStage(FrameStage::PrePhysics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::PrePhysics)] +=
            StageTimer.LapSeconds() * 1000.0;

        ActiveWorld.StepSimulation(Config.FixedTimestepSeconds, SimSpeed);
        InvokeStage(FrameStage::Physics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Physics)] += StageTimer.LapSeconds() * 1000.0;

        ActiveWorld.SyncTransforms();
        InvokeStage(FrameStage::TransformSync, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::TransformSync)] +=
            StageTimer.LapSeconds() * 1000.0;

        InvokeStage(FrameStage::PostPhysics, Context);
        ActiveWorld.FlushCommands();
        CurrentStageMs[static_cast<usize>(FrameStage::PostPhysics)] +=
            StageTimer.LapSeconds() * 1000.0;

        InvokeStage(FrameStage::Anim, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Anim)] += StageTimer.LapSeconds() * 1000.0;

        Context.Input.PressedMask = 0;
        Context.Input.ReleasedMask = 0;
        ++Stats.SimTicksExecuted;
    }

    // 3. Render extraction & submission pipeline
    Context.SimTick = Stats.SimTicksExecuted;
    Context.InterpolationAlpha = StepRes.Alpha;

    StageTimer.Reset();
    if (IsGraphicsActive()) {
        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            RendererLayer->SetRenderScene(BuildWorldRenderScene(true));
        } else {
            RendererLayer->SyncDemoScene(Context.FrameIndex, Context.SimTick,
                                         Config.FixedTimestepSeconds);
        }
    } else if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
        ActiveWorld.SyncTransforms();
        ActiveWorld.GetDebugDraw().EndFrame();
    }
    InvokeStage(FrameStage::RenderSync, Context);
    CurrentStageMs[static_cast<usize>(FrameStage::RenderSync)] += StageTimer.LapSeconds() * 1000.0;

    InvokeStage(FrameStage::Render, Context);
    if (IsGraphicsActive()) {
        if (!RendererLayer->RenderFrame(false)) {
            PLANA_LOG_ERROR("Runtime", "Renderer::RenderFrame failed on frame {}", CurrentFrame);
            return false;
        }
    }
    CurrentStageMs[static_cast<usize>(FrameStage::Render)] += StageTimer.LapSeconds() * 1000.0;

    const f64 FrameWallMs = StepWallTimer.ElapsedMillis();
    ++Stats.FramesExecuted;
    Stats.LastFrameTimeMs = FrameWallMs;
    Stats.TotalWallTimeMs += FrameWallMs;
    Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
    Stats.AvgFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.FramesExecuted);
    Stats.LastFrameArenaBytes = FrameAllocator->GetUsedBytes();
    Stats.PeakFrameArenaBytes = std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());

    for (usize Idx = 0; Idx < CurrentStageMs.size(); ++Idx) {
        RecordStageDuration(static_cast<FrameStage>(Idx), CurrentStageMs[Idx]);
    }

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

nlohmann::json Runtime::CapturePerfSnapshot(bool ResetPeaks) {
    nlohmann::json CpuStagesJson = nlohmann::json::object();
    for (usize Idx = 0; Idx < Stats.StageTimings.size(); ++Idx) {
        const auto Stage = static_cast<FrameStage>(Idx);
        const StageTimingStats& Timing = Stats.StageTimings[Idx];
        CpuStagesJson[FrameStageToString(Stage)] = {
            {"last_ms", Timing.LastMs},
            {"avg_ms", Timing.AvgMs},
            {"max_ms", Timing.MaxMs},
        };
    }

    nlohmann::json GpuJson{
        {"graphics_active", IsGraphicsActive()},
        {"timestamps_supported", false},
        {"frame_time_ms", 0.0},
        {"draw_calls", 0u},
        {"triangles_submitted", 0u},
        {"debug_lines_submitted", 0u},
        {"passes", nlohmann::json::array()},
    };

    nlohmann::json ValidationJson{
        {"enabled", false},
        {"error_count", 0u},
        {"warning_count", 0u},
    };

    if (IsGraphicsActive()) {
        rhi::Device& Dev = RendererLayer->GetDevice();
        Dev.WaitIdle();

        const render::RenderFrameStats& RStats = RendererLayer->GetLastFrameStats();
        nlohmann::json PassesArray = nlohmann::json::array();
        for (const rhi::GpuPassTiming& Pass : Dev.GetLastGpuPassTimings()) {
            PassesArray.push_back({
                {"name", Pass.Name},
                {"duration_ms", Pass.DurationMs},
            });
        }

        GpuJson = {
            {"graphics_active", true},
            {"timestamps_supported", Dev.GetProperties().SupportsTimestampQueries},
            {"frame_time_ms", Dev.GetLastGpuFrameTimeMs()},
            {"draw_calls", RStats.DrawCalls},
            {"triangles_submitted", RStats.TrianglesSubmitted},
            {"debug_lines_submitted", RStats.DebugLinesSubmitted},
            {"passes", std::move(PassesArray)},
        };

        const rhi::ValidationStats Val = Dev.GetValidationStats();
        ValidationJson = {
            {"enabled", Dev.IsValidationEnabled()},
            {"error_count", Val.ErrorCount},
            {"warning_count", Val.WarningCount},
        };
    }

    nlohmann::json Snapshot{
        {"instance_name", Config.InstanceName},
        {"frames_executed", Stats.FramesExecuted},
        {"sim_ticks_executed", Stats.SimTicksExecuted},
        {"frame_wall_time_ms",
         {
             {"last_ms", Stats.LastFrameTimeMs},
             {"avg_ms", Stats.AvgFrameTimeMs},
             {"max_ms", Stats.MaxFrameTimeMs},
             {"total_ms", Stats.TotalWallTimeMs},
         }},
        {"cpu_stages_ms", std::move(CpuStagesJson)},
        {"gpu", std::move(GpuJson)},
        {"memory",
         {
             {"frame_arena_last_bytes", Stats.LastFrameArenaBytes},
             {"frame_arena_peak_bytes", Stats.PeakFrameArenaBytes},
             {"frame_arena_capacity_bytes",
              FrameAllocator != nullptr ? FrameAllocator->GetCapacityBytes() : 0ULL},
         }},
        {"world",
         {
             {"alive_entities", ActiveWorld.GetAliveEntityCount()},
             {"debug_lines", ActiveWorld.GetDebugDraw().GetLineCount()},
             {"hot_reload_events", Stats.HotReloadEventsApplied},
         }},
        {"validation", std::move(ValidationJson)},
    };

    if (ResetPeaks) {
        Stats.MaxFrameTimeMs = Stats.LastFrameTimeMs;
        Stats.PeakFrameArenaBytes = Stats.LastFrameArenaBytes;
        for (StageTimingStats& Timing : Stats.StageTimings) {
            Timing.MaxMs = Timing.LastMs;
        }
    }

    return Snapshot;
}

nlohmann::json Runtime::Inspect() const {
    nlohmann::json Json{
        {"subsystem", "plana::runtime::Runtime"},
        {"instance_name", Config.InstanceName},
        {"initialized", Initialized},
        {"mode", Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"graphics_active", IsGraphicsActive()},
        {"fixed_timestep_seconds", Config.FixedTimestepSeconds},
        {"random_seed", Config.RandomSeed},
        {"agent_ipc_port_configured", Config.AgentIpcPort},
        {"stats",
         {
             {"frames_executed", Stats.FramesExecuted},
             {"sim_ticks_executed", Stats.SimTicksExecuted},
             {"last_frame_time_ms", Stats.LastFrameTimeMs},
             {"total_wall_time_ms", Stats.TotalWallTimeMs},
             {"avg_frame_time_ms", Stats.AvgFrameTimeMs},
             {"max_frame_time_ms", Stats.MaxFrameTimeMs},
             {"peak_frame_arena_bytes", Stats.PeakFrameArenaBytes},
             {"hot_reload_events_applied", Stats.HotReloadEventsApplied},
         }},
        {"job_system", Jobs.Inspect()},
        {"platform", PlatformLayer.Inspect()},
        {"vfs", Vfs.Inspect()},
        {"file_watcher", Watcher.Inspect()},
        {"tuning", Tuning.Inspect()},
        {"world", ActiveWorld.Inspect()},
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

void Runtime::RecordStageDuration(FrameStage Stage, f64 DurationMs) noexcept {
    const auto Idx = static_cast<usize>(Stage);
    if (Idx >= Stats.StageTimings.size()) {
        return;
    }
    StageTimingStats& Entry = Stats.StageTimings[Idx];
    Entry.LastMs = DurationMs;
    Entry.TotalMs += DurationMs;
    Entry.MaxMs = std::max(Entry.MaxMs, DurationMs);
    if (Stats.FramesExecuted > 0) {
        Entry.AvgMs = Entry.TotalMs / static_cast<f64>(Stats.FramesExecuted);
    }
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSeconds) {
    if (Config.DemoScene != render::DemoSceneKind::WorldScene) {
        return;
    }

    const bool HasMove = glm::dot(Input.MoveAxis, Input.MoveAxis) > 1e-6f ||
                         Input.IsDown(platform::InputButton::Jump) ||
                         Input.IsDown(platform::InputButton::Crouch);
    const bool HasLook = Input.IsDown(platform::InputButton::SecondaryAction) &&
                         glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    const world::EngineTuningParams& Params = Tuning.GetEngineParams();
    f32 Speed = Params.CameraMoveSpeed;
    if (Input.IsDown(platform::InputButton::Sprint)) {
        Speed *= Params.CameraSprintMultiplier;
    }

    ActiveWorld
        .EachDeterministic<world::NameComponent, world::TransformComponent, world::CameraComponent>(
            [&](world::EntityId /*Entity*/, const world::NameComponent& NameComp,
                world::TransformComponent& Trans, const world::CameraComponent& Cam) {
                if (!Cam.Primary || NameComp.Tag != "FreeCamera") {
                    return;
                }

                if (HasLook) {
                    const f32 YawDelta = Input.LookDelta.x * Params.CameraLookSensitivity;
                    const f32 PitchDelta = -Input.LookDelta.y * Params.CameraLookSensitivity;

                    const core::Vec3 CurForward = Trans.GetForward();
                    const f32 CurPitch = std::asin(std::clamp(CurForward.y, -1.0f, 1.0f));
                    const f32 CurYaw = std::atan2(CurForward.x, -CurForward.z);

                    constexpr f32 MaxPitch = glm::radians(89.0f);
                    const f32 NewPitch = std::clamp(CurPitch + PitchDelta, -MaxPitch, MaxPitch);
                    const f32 NewYaw = CurYaw + YawDelta;

                    const core::Quat YawQuat =
                        glm::angleAxis(-NewYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                    const core::Quat PitchQuat =
                        glm::angleAxis(NewPitch, core::Vec3{1.0f, 0.0f, 0.0f});
                    Trans.Rotation = glm::normalize(YawQuat * PitchQuat);
                }

                if (HasMove) {
                    core::Vec3 LocalDir =
                        Trans.GetRight() * Input.MoveAxis.x + Trans.GetForward() * Input.MoveAxis.y;
                    if (Input.IsDown(platform::InputButton::Jump)) {
                        LocalDir += core::Vec3{0.0f, 1.0f, 0.0f};
                    }
                    if (Input.IsDown(platform::InputButton::Crouch)) {
                        LocalDir -= core::Vec3{0.0f, 1.0f, 0.0f};
                    }
                    if (glm::dot(LocalDir, LocalDir) > 1e-6f) {
                        LocalDir = glm::normalize(LocalDir);
                        const core::Vec3 StepDelta =
                            LocalDir * (Speed * static_cast<f32>(DeltaSeconds));
                        Trans.Position = Trans.Position.Translated(StepDelta);
                    }
                }
            });
}

}  // namespace plana::runtime
