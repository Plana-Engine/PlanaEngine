// A scene that has just been loaded plays once its assets are there: its first tick waits until everything the scene
// names is loaded, and its first picture until everything that tick spawned is loaded and on the GPU too. No tick runs
// in between, so the simulation, a recording and a replay do not depend on how long the loading took.

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/SceneLoading.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

void SceneLoadingState::StartOver() {
    Assets.Clear();
    Stage = SceneLoadStage::AwaitsFirstTick;
    WorldChanged = true;
    MovedTicks = 0;
    SinceLoaded.Reset();
    Progress = 0.0f;
    ScreenFailed = false;
}

// Headless runs that count time in ticks load each asset where it is used. A paused world is there to be looked at and
// edited, so it is drawn at once and its assets appear as they load.
bool Runtime::Impl::WaitsForSceneAssets() const noexcept {
    return !ExtractConfig.DeterministicClock && !SimulationPaused;
}

bool Runtime::Impl::IsSceneLoading() const noexcept {
    return WaitsForSceneAssets() && SceneLoading.Stage != SceneLoadStage::Shown;
}

bool Runtime::Impl::HoldsSceneTicks() {
    if (!WaitsForSceneAssets()) {
        return false;
    }
    switch (SceneLoading.Stage) {
        case SceneLoadStage::AwaitsFirstTick:
            return !UpdateSceneAssets();
        case SceneLoadStage::AwaitsFirstPicture:
            return true;
        case SceneLoadStage::Shown:
            return false;
    }
    std::unreachable();
}

bool Runtime::Impl::HoldsScenePicture() {
    switch (SceneLoading.Stage) {
        case SceneLoadStage::AwaitsFirstTick:
            return true;
        case SceneLoadStage::AwaitsFirstPicture:
            return WaitsForSceneAssets() && !IsFirstPictureReady();
        case SceneLoadStage::Shown:
            return false;
    }
    std::unreachable();
}

bool Runtime::Impl::UpdateSceneAssets() {
    SceneLoadingState& Loading = SceneLoading;
    if (std::exchange(Loading.WorldChanged, false)) {
        Loading.Assets.AddWorld(ActiveWorld);
    }
    // The shaders are compiled together once all are known: one batch takes as long as its slowest shader.
    return Loading.Assets.Update() &&
        (!Owner.IsGraphicsActive() || RendererLayer->PrepareCustomSurfaces(Loading.Assets.GetCustomShaders()));
}

bool Runtime::Impl::IsFirstPictureReady() {
    if (!UpdateSceneAssets()) {
        return false;
    }
    if (Owner.IsGraphicsActive() && !RendererLayer->PrepareSceneAssets(Owner.BuildWorldRenderScene({}))) {
        return false;
    }
    const SceneLoadingState& Loading = SceneLoading;
    const auto& Params = ActiveWorld.GetTuning<gameplay::LoadingScreenParams>();
    return !Loading.ScreenShown.has_value() ||
        Loading.ScreenShown->ElapsedMs() >= static_cast<f64>(Params.MinShownSec) * 1000.0;
}

void Runtime::Impl::BeginSceneTick() {
    SceneLoadingState& Loading = SceneLoading;
    if (Loading.Stage == SceneLoadStage::AwaitsFirstTick) {
        // The tick sees the game's own screens only, and a recording begins with them.
        CloseLoadingScreen();
        Loading.Stage = SceneLoadStage::AwaitsFirstPicture;
        Loading.WorldChanged = true;
    }
}

void Runtime::Impl::WriteSceneReadyIfDue(f64 TickDeltaSec) {
    constexpr u32 ReadyInTick = 2;
    u32& MovedTicks = SceneLoading.MovedTicks;
    if (TickDeltaSec <= 0.0 || MovedTicks == ReadyInTick) {
        return;
    }
    ++MovedTicks;
    if (MovedTicks == ReadyInTick) {
        ActiveWorld.WriteMessage(gameplay::SceneReadyMessage{});
    }
}

void Runtime::Impl::NoteScenePictureShown() {
    SceneLoadingState& Loading = SceneLoading;
    if (std::exchange(Loading.Stage, SceneLoadStage::Shown) == SceneLoadStage::Shown || !WaitsForSceneAssets()) {
        return;
    }
    PLANA_LOG_INFO(
        "Scene '{}' ready after {:.2f} s: {} assets",
        Owner.GetLoadedScenePath(),
        Loading.SinceLoaded.ElapsedMs() / 1000.0,
        Loading.Assets.GetCount()
    );
    Loading.ScreenShown.reset();
    // The time spent on the first picture is not played.
    Latch.Reset();
    Stepper.Reset();
    Pacer.Reset();
    FrameTimer.Reset();
}

core::Result<void> Runtime::Impl::RunLoadingFrame(const FrameContext& Context) {
    PLANA_PROFILE_SCOPE("Runtime::RunLoadingFrame");
    OpenLoadingScreenIfDue();
    RunFrameHooks(FrameHookPoint::BeforeRender, Context);
    if (SceneLoading.OpenScreen.empty()) {
        // The last picture stays.
        if (WaitsForSceneAssets()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } else {
        RunUiFrame(Context.FrameDeltaSec);
        if (Owner.IsGraphicsActive()) {
            RendererLayer->ClearRenderScene();
            if (core::Result<render::FrameDraw> Frame =
                    RendererLayer->RenderFrame(FrameRecording.has_value(), render::CaptureSource::Viewport);
                !Frame) {
                return core::Fail(std::move(Frame).error().WithContext("the loading screen was not drawn"));
            }
        }
    }
    RecordFrameImage();
    return {};
}

void Runtime::Impl::OpenLoadingScreenIfDue() {
    SceneLoadingState& Loading = SceneLoading;
    const auto& Params = ActiveWorld.GetTuning<gameplay::LoadingScreenParams>();
    if (!WaitsForSceneAssets() || !Params.Screen.IsSet() ||
        Loading.SinceLoaded.ElapsedMs() < static_cast<f64>(Params.ShowAfterSec) * 1000.0) {
        return;
    }
    const f32 Loaded = static_cast<f32>(Loading.Assets.GetLoadedCount());
    const f32 Count = static_cast<f32>(std::max(1u, Loading.Assets.GetCount()));
    // Loaded assets name more assets, so the count grows; the player sees no step back.
    Loading.Progress = std::max(Loading.Progress, Loaded / Count);
    ActiveWorld.SetResource(gameplay::SceneLoadingResource{.Progress = Loading.Progress});
    if (Loading.ScreenFailed || (!Loading.OpenScreen.empty() && Ui->IsScreenOpen(Loading.OpenScreen))) {
        return;
    }
    const std::string& Path = Params.Screen.GetPath();
    core::Result<core::Json> Screen = ReadAndWatchUiScreenFile(Path);
    if (const core::Result<void> Opened =
            Screen ? Ui->OpenScreen(Path, *Screen) : core::Fail(std::move(Screen).error());
        !Opened) {
        Loading.ScreenFailed = true;
        PLANA_LOG_ERROR("No loading screen: {}", Opened.error().Message);
        return;
    }
    Loading.OpenScreen = Path;
    if (!Loading.ScreenShown.has_value()) {
        Loading.ScreenShown.emplace();
    }
}

void Runtime::Impl::CloseLoadingScreen() {
    const std::string Screen = std::exchange(SceneLoading.OpenScreen, {});
    if (Screen.empty()) {
        return;
    }
    ActiveWorld.SetResource(gameplay::SceneLoadingResource{});
    if (Ui->IsScreenOpen(Screen)) {
        if (const core::Result<void> Closed = Ui->CloseScreen(Screen); !Closed) {
            PLANA_LOG_ERROR("The loading screen did not close: {}", Closed.error().Message);
        }
    }
}

}  // namespace plana::runtime
