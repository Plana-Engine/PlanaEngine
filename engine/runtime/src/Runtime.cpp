#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AudioSystems.h"
#include "RuntimeImpl.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/cloth/Cloth.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/CameraShake.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/SceneLoading.h"
#include "plana/landscape/LandscapeComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/water/Water.h"
#include "plana/weather/Weather.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace plana::runtime {

void Runtime::RegisterEngineComponents(world::World& TargetWorld) {
    render_extract::RenderExtractor::RegisterComponents(TargetWorld);
    TargetWorld.RegisterGameTuning<platform::InputBindingsParams>();
    TargetWorld.RegisterGameTuning<platform::InputPromptParams>();
    TargetWorld.RegisterTuning<world::DebugDrawParams>();
    RegisterSoundTypes(TargetWorld);
    physics::PhysicsWorld::RegisterComponents(TargetWorld);
    anim::AnimationEngine::RegisterComponents(TargetWorld);
    cloth::RegisterClothTypes(TargetWorld);
    gameplay::RegisterCameraRigComponents(TargetWorld);
    gameplay::RegisterCameraShakeTypes(TargetWorld);
    gameplay::RegisterPlayerComponents(TargetWorld);
    gameplay::RegisterGameStateTypes(TargetWorld);
    gameplay::RegisterSaveGameTypes(TargetWorld);
    gameplay::RegisterMultiplayerTypes(TargetWorld);
    gameplay::RegisterSceneLoadingTypes(TargetWorld);
    gameplay::RegisterInteractionTypes(TargetWorld);
    gameplay::RegisterUiActionTypes(TargetWorld);
    gameplay::RegisterUiScreenTypes(TargetWorld);
    gameplay::RegisterKinematicMoverTypes(TargetWorld);
    navigation::RegisterNavigationTypes(TargetWorld);
    ai::RegisterPerceptionTypes(TargetWorld);
    ai::RegisterBehaviorTypes(TargetWorld);
    water::RegisterWaterTypes(TargetWorld);
    landscape::RegisterLandscapeTypes(TargetWorld);
    weather::RegisterWeatherTypes(TargetWorld);
}

Runtime::Runtime()
    : Self(std::make_unique<Impl>(*this, RuntimeConfig{}, nullptr)) {
    RegisterEngineComponents(Self->ActiveWorld);
}

Runtime::~Runtime() {
    Shutdown();
}

bool Runtime::IsInitialized() const noexcept {
    return Self->Initialized;
}

void Runtime::SetFreeCameraEnabled(bool Enabled) noexcept {
    Self->FreeCameraEnabled = Enabled;
    if (auto* const Drawn = Self->ActiveWorld.TryGetResource<gameplay::DrawnCameraInput>()) {
        Drawn->FreeFlyMovesPerFrame = Self->FreeFlyMovesPerFrame();
    }
}

void Runtime::SetViewerCameraEnabled(bool Enabled) noexcept {
    Self->ViewerCamera.Enabled = Enabled;
}

ViewerCameraInfo Runtime::GetViewerCameraInfo() const noexcept {
    const render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    return ViewerCameraInfo{
        .Enabled = Viewer.Enabled,
        .Placed = Viewer.Placed,
        .Position = Viewer.Pose.Position,
        .Rotation = Viewer.Pose.Rotation,
    };
}

void Runtime::Impl::UpdateMouseLock(platform::InputFrame& Input) {
    platform::Platform& PlatformRef = PlatformLayer;
    if (Config.Mode == RuntimeMode::Headless) {
        return;
    }
    const bool RigWantsLock = gameplay::WantsMouseLock(ActiveWorld) && !SimulationInputSuppressed &&
        !ViewerCamera.Enabled && !SimulationPaused && !Owner.IsGamePaused() && !UiTakesAllInput;
    if (PlatformRef.IsMouseLocked()) {
        if (!RigWantsLock) {
            PlatformRef.UnlockMouse();
        }
        return;
    }
    const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft);
    if (!RigWantsLock || Input.ForGame || !FreeCameraEnabled || (!Clicked && !MouseLockedWithoutClick)) {
        return;
    }
    if (!PlatformRef.LockMouse()) {
        return;
    }
    if (Clicked) {
        Input.ConsumeKeyPress(platform::KeyCode::MouseLeft);
        TakenKeys.Add(platform::KeyCode::MouseLeft);
    }
}

// So the view can keep turning past the edge of the monitor, and the pointer is back where it was after it.
void Runtime::Impl::UpdateFlightMouseLock(const platform::InputFrame& Devices) {
    platform::Platform& PlatformRef = PlatformLayer;
    const bool Flies =
        FreeCameraEnabled && Config.Mode != RuntimeMode::Headless && Devices.IsKeyDown(platform::KeyCode::MouseRight);
    if (Flies && !PlatformRef.IsMouseLocked()) {
        // The camera also turns without the lock.
        [[maybe_unused]] const bool Locked = PlatformRef.LockMouse();
    } else if (!Flies && PlatformRef.IsMouseLocked()) {
        PlatformRef.UnlockMouse();
    }
}

void Runtime::SetMouseLockedWithoutClick(bool WithoutClick) noexcept {
    Self->MouseLockedWithoutClick = WithoutClick;
}

void Runtime::SetSimulationInputSuppressed(bool Suppressed) noexcept {
    Self->SimulationInputSuppressed = Suppressed;
}

bool Runtime::SubmitPlayerInput(u32 Slot, const platform::ResolvedInputActions& Actions) {
    if (Slot == 0u || Slot >= gameplay::MaxPlayerSlots) {
        return false;
    }
    Self->SubmittedPlayerInputs[Slot] = Actions;
    Self->PlayerInputSubmitted = true;
    return true;
}

core::Result<void> Runtime::SendRecordedRequest(std::string_view TypeName, const core::Json& Fields) {
    if (core::Result<void> Sent = Self->ActiveWorld.SendRequestJson(TypeName, Fields); !Sent) {
        return Sent;
    }
    Self->RecordRepeatedChange({.What = RepeatedChange::Kind::Request, .Name = std::string(TypeName), .Value = Fields});
    return {};
}

void Runtime::SetSimulationPaused(bool Paused) noexcept {
    Self->SimulationPaused = Paused;
    if (!Paused) {
        Self->PendingSimulationSteps = 0;
    }
}

void Runtime::RequestFullReload() noexcept {
    Self->FullReloadRequested = true;
}

std::optional<u32> Runtime::TakeFullReloadCount() noexcept {
    return std::exchange(Self->FullReloadCount, std::nullopt);
}

bool Runtime::IsSimulationPaused() const noexcept {
    return Self->SimulationPaused;
}

bool Runtime::IsGamePaused() const noexcept {
    const auto* const State = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>();
    return State != nullptr && State->IsPaused();
}

bool Runtime::Impl::IsTimeHeld() const noexcept {
    return SimulationPaused || Owner.IsGamePaused();
}

void Runtime::SetMaterialOverrides(std::shared_ptr<const render::MaterialOverrideMap> Overrides) noexcept {
    Self->MaterialOverrides = std::move(Overrides);
}

std::shared_ptr<const render::MaterialOverrideMap> Runtime::GetMaterialOverrides() const noexcept {
    return Self->MaterialOverrides;
}

void Runtime::SetSavedMaterialLook(std::string_view MaterialPath, core::Json Look) {
    Self->SavedMaterialLooks.insert_or_assign(std::string(MaterialPath), std::move(Look));
}

void Runtime::Impl::DropCookedMaterialLooks() {
    std::erase_if(SavedMaterialLooks, [this](const auto& Saved) {
        const auto& [Path, Look] = Saved;
        asset::MaterialBinaryDescription Cooked{};
        std::string SourceName;
        if (!LoadCookedMaterial(Assets, Path, Cooked, SourceName) ||
            asset::DescribeMaterialRuleFields(Cooked) != Look) {
            return false;
        }
        if (DescribeMaterialLook(Owner, Path) == Look) {
            ResetMaterialOverrides(Owner, Path);
        }
        return true;
    });
}

core::Json Runtime::GetSavedMaterialLook(std::string_view MaterialPath) const {
    const auto Found = Self->SavedMaterialLooks.find(MaterialPath);
    return Found != Self->SavedMaterialLooks.end() ? Found->second : core::Json{};
}

void Runtime::RequestSimulationStep(u32 Ticks) noexcept {
    if (!Self->SimulationPaused || Ticks == 0) {
        return;
    }
    const u32 Room = std::numeric_limits<u32>::max() - Self->PendingSimulationSteps;
    Self->PendingSimulationSteps += std::min(Ticks, Room);
}

void Runtime::DropSimulationSteps() noexcept {
    Self->PendingSimulationSteps = 0;
}

u32 Runtime::GetPendingSimulationSteps() const noexcept {
    return Self->PendingSimulationSteps;
}

void Runtime::SetPlaySpeed(f64 Speed) noexcept {
    Self->PlaySpeed = std::isfinite(Speed) ? std::clamp(Speed, MinPlaySpeed, MaxPlaySpeed) : 1.0;
}

f64 Runtime::GetPlaySpeed() const noexcept {
    return Self->PlaySpeed;
}

const core::LogHistory& Runtime::GetLogHistory() const noexcept {
    return Self->Logs;
}

const std::map<std::string, std::string>& Runtime::GetFileProblems() const noexcept {
    return Self->FileProblems;
}

const std::string& Runtime::GetLoadedScenePath() const noexcept {
    return Self->WatchedSceneLogicalPath;
}

core::JobSystem& Runtime::GetJobSystem() noexcept {
    return Self->Jobs;
}

const core::JobSystem& Runtime::GetJobSystem() const noexcept {
    return Self->Jobs;
}

platform::Platform& Runtime::GetPlatform() noexcept {
    return Self->PlatformLayer;
}

const platform::Platform& Runtime::GetPlatform() const noexcept {
    return Self->PlatformLayer;
}

platform::VirtualFileSystem& Runtime::GetVfs() noexcept {
    return Self->Vfs;
}

const platform::VirtualFileSystem& Runtime::GetVfs() const noexcept {
    return Self->Vfs;
}

asset::AssetManager& Runtime::GetAssetManager() noexcept {
    return Self->Assets;
}

const asset::AssetManager& Runtime::GetAssetManager() const noexcept {
    return Self->Assets;
}

ParticleEffectEdits& Runtime::GetParticleEffectEdits() noexcept {
    return Self->ParticleEdits;
}

const ParticleEffectEdits& Runtime::GetParticleEffectEdits() const noexcept {
    return Self->ParticleEdits;
}

world::World& Runtime::GetWorld() noexcept {
    return Self->ActiveWorld;
}

const world::World& Runtime::GetWorld() const noexcept {
    return Self->ActiveWorld;
}

gameplay::IGameModule* Runtime::TryGetGameModule() const noexcept {
    return Self->GameModule;
}

bool Runtime::IsSceneGameModuleMismatched() const noexcept {
    return Self->SceneGameModuleMismatch;
}

const platform::InputActionMap& Runtime::GetInputActionMap() const noexcept {
    return Self->InputActions[0];
}

physics::PhysicsWorld& Runtime::GetPhysicsWorld() noexcept {
    return Self->Physics;
}

const physics::PhysicsWorld& Runtime::GetPhysicsWorld() const noexcept {
    return Self->Physics;
}

anim::AnimationEngine& Runtime::GetAnimationEngine() noexcept {
    return Self->Animation;
}

const anim::AnimationEngine& Runtime::GetAnimationEngine() const noexcept {
    return Self->Animation;
}

audio::AudioEngine& Runtime::GetAudioEngine() noexcept {
    return Self->Audio;
}

const audio::AudioEngine& Runtime::GetAudioEngine() const noexcept {
    return Self->Audio;
}

world::SystemScheduler& Runtime::GetSystemScheduler() noexcept {
    return Self->Systems;
}

const world::SystemScheduler& Runtime::GetSystemScheduler() const noexcept {
    return Self->Systems;
}

render::Renderer* Runtime::TryGetRenderer() noexcept {
    return Self->RendererLayer.get();
}

const world::World* Runtime::TryGetUiWorld() const noexcept {
    return Self->Ui != nullptr ? &std::as_const(*Self->Ui).GetWorld() : nullptr;
}

ui::UiWorld* Runtime::TryGetUi() noexcept {
    return Self->Ui.get();
}

const render::Renderer* Runtime::TryGetRenderer() const noexcept {
    return Self->RendererLayer.get();
}

const RuntimeConfig& Runtime::GetConfig() const noexcept {
    return Self->Config;
}

const RuntimeStats& Runtime::GetStats() const noexcept {
    return Self->Stats;
}

bool Runtime::IsGraphicsActive() const noexcept {
    return Self->RendererLayer != nullptr && Self->RendererLayer->IsInitialized();
}

u64 Runtime::RegisterFrameHook(FrameHookPoint Point, FrameHook Hook) {
    if (!Hook) {
        return 0ULL;
    }
    const u64 Id = Self->NextCallbackId++;
    Self->FrameHooks.push_back(
        Impl::FrameHookEntry{
            .Id = Id,
            .Point = Point,
            .Hook = std::move(Hook),
        }
    );
    return Id;
}

void Runtime::UnregisterFrameHook(u64 HookId) {
    if (HookId == 0ULL) {
        return;
    }
    std::erase_if(Self->FrameHooks, [HookId](const Impl::FrameHookEntry& Item) {
        return Item.Id == HookId;
    });
}

u64 Runtime::RegisterFrameBoundaryHook(FrameBoundaryHook Hook) {
    if (!Hook) {
        return 0ULL;
    }
    const u64 Id = Self->NextCallbackId++;
    Self->BoundaryHooks.push_back(
        Impl::BoundaryHookEntry{
            .Id = Id,
            .Hook = std::move(Hook),
        }
    );
    return Id;
}

void Runtime::UnregisterFrameBoundaryHook(u64 HookId) {
    if (HookId == 0ULL) {
        return;
    }
    std::erase_if(Self->BoundaryHooks, [HookId](const Impl::BoundaryHookEntry& Item) {
        return Item.Id == HookId;
    });
}

render::RenderScene Runtime::BuildWorldRenderScene(const render_extract::RenderExtractOptions& Options) {
    Self->ActiveWorld.SyncTransforms();
    Self->UpdateActiveCamera();
    const world::FrameTime FrameShown = *Self->ActiveWorld.TryGetResource<world::FrameTime>();
    world::FrameTime CaptureTime = FrameShown;
    CaptureTime.LatestTick = Self->Stats.SimTicksExecuted;
    if (!Options.InterpolateBetweenTicks) {
        CaptureTime.InterpolationAlpha = 1.0;
    }
    Self->ActiveWorld.SetResource(CaptureTime);
    Self->Extractor.BeginCapture(Options);
    world::SystemContext ExtractContext{.TargetWorld = &Self->ActiveWorld};
    const core::Result<void> Extracted = Self->RunSystemStage(world::SystemStage::Extract, ExtractContext);
    if (!Extracted) {
        PLANA_LOG_ERROR("The world was not extracted for a capture: {}", Extracted.error().Message);
    }
    Self->ActiveWorld.SetResource(FrameShown);
    std::optional<render::RenderScene> Captured = Self->Extractor.EndCapture();
    return Extracted && Captured.has_value() ? *std::move(Captured) : render::RenderScene{};
}

core::Result<void> Runtime::Impl::PrepareCapture(bool WaitForAssets) {
    if (!Owner.IsGraphicsActive()) {
        return core::Fail(core::ErrorCode::Unsupported, "a capture needs a runtime that renders");
    }
    return RerunAnimationStage(WaitForAssets);
}

core::Result<void> Runtime::Impl::CaptureDrawnFrame(render::ImageRgba8& OutImage, render::CaptureSource Source) {
    core::Result<render::FrameDraw> Frame = RendererLayer->RenderFrame(true, Source);
    if (!Frame) {
        return core::Fail(std::move(Frame).error());
    }
    if (*Frame == render::FrameDraw::Skipped) {
        return core::Fail(core::ErrorCode::Refused, "the window is minimized or changing size, so nothing was drawn");
    }
    if (!RendererLayer->ReadLastFrameImage(OutImage)) {
        return core::Fail(core::ErrorCode::DeviceLost, "the drawn image was not read back from the GPU");
    }
    return {};
}

core::Result<void> Runtime::RenderAndCaptureOffscreen(
    render::ImageRgba8& OutImage,
    bool WaitForAssets,
    render::CaptureSource Source
) {
    if (core::Result<void> Ready = Self->PrepareCapture(WaitForAssets); !Ready) {
        return Ready;
    }
    render::RenderScene Scene = BuildWorldRenderScene({.WaitForAssets = WaitForAssets});
    if (WaitForAssets) {
        Scene.PostProcess.ForceInstantExposure = true;
    }
    Self->RendererLayer->SetRenderScene(std::move(Scene));
    Self->RunCaptureHooksAndUi();
    return Self->CaptureDrawnFrame(OutImage, Source);
}

void Runtime::Impl::RunCaptureHooksAndUi() {
    if (InRenderSync) {
        return;
    }
    const FrameContext CaptureContext{
        .FrameIndex = Stats.FramesExecuted,
        .SimTick = Stats.SimTicksExecuted,
        .FixedDeltaSec = Config.GetFixedTimestepSec(),
        .FrameDeltaSec = Config.GetFixedTimestepSec(),
        .InterpolationAlpha = 1.0,
    };
    RunFrameHooks(FrameHookPoint::BeforeRender, CaptureContext);
    RunUiFrame(0.0);
}

core::Result<void> Runtime::RenderAndCaptureSettled(render::ImageRgba8& OutImage) {
    if (core::Result<void> Ready = Self->PrepareCapture(true); !Ready) {
        return Ready;
    }
    render::RenderScene Still = BuildWorldRenderScene({.WaitForAssets = true, .HoldStill = true});
    render::RenderScene Shown = BuildWorldRenderScene({.WaitForAssets = true});
    return Self->CaptureSettled(OutImage, std::move(Still), std::move(Shown), Impl::CaptureUi::Shown);
}

core::Result<void> Runtime::RenderAndCaptureFromView(
    render::ImageRgba8& OutImage,
    const world::TransformComponent& View
) {
    if (core::Result<void> Ready = Self->PrepareCapture(true); !Ready) {
        return Ready;
    }
    render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
    const render_extract::ViewerCameraState Saved = Viewer;
    Viewer.Enabled = true;
    Viewer.Placed = true;
    Viewer.Pose = View;
    Viewer.Lens = Self->FindGameLens();
    render::RenderScene Scene = BuildWorldRenderScene({.WaitForAssets = true, .HoldStill = true});
    Viewer = Saved;
    render::RenderScene Shown = Scene;
    return Self->CaptureSettled(OutImage, std::move(Scene), std::move(Shown), Impl::CaptureUi::Hidden);
}

// The image depends on the scene alone, not on the frames drawn before: the capture is a cut, and it is taken once the
// renderer has settled. The next live frame is a cut back.
core::Result<void> Runtime::Impl::CaptureSettled(
    render::ImageRgba8& OutImage,
    render::RenderScene Still,
    render::RenderScene Shown,
    CaptureUi UiInImage
) {
    constexpr u64 CaptureCutSalt = 0x9E3779B97F4A7C15ULL;
    const u64 CutKey = ++CapturesTaken * CaptureCutSalt;
    render::Renderer& Target = *RendererLayer;
    for (render::RenderScene* const Scene : {&Still, &Shown}) {
        Scene->CameraCutKey = CutKey;
        Scene->PostProcess.ForceInstantExposure = true;
    }
    Target.SetRenderScene(std::move(Still));
    if (core::Result<void> Settled = Target.RenderUntilSettled(); !Settled) {
        return Settled;
    }
    Target.SetRenderScene(std::move(Shown));
    // Every frame uses up the UI it is given, so the UI is drawn for the captured frame, after the settling ones.
    if (UiInImage == CaptureUi::Shown) {
        RunCaptureHooksAndUi();
    } else {
        Target.SetUiDrawList(render::UiDrawLayer::Game, {});
    }
    return CaptureDrawnFrame(OutImage, render::CaptureSource::Window);
}

void Runtime::StartFrameRecording(
    f64 FrameSec,
    const std::optional<world::TransformComponent>& View,
    FrameImageHook OnImage
) {
    StopFrameRecording();
    FrameRecordingState& Recording = Self->FrameRecording.emplace();
    Recording.FrameSec = FrameSec;
    Recording.NextFrame = std::chrono::steady_clock::now();
    Recording.OnImage = std::move(OnImage);
    if (View.has_value()) {
        render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
        Recording.ReplacedView = Viewer;
        Viewer.Enabled = true;
        Viewer.Placed = true;
        Viewer.Pose = *View;
        Viewer.Lens = Self->FindGameLens();
        ++Viewer.CutSerial;
    }
}

void Runtime::StopFrameRecording() {
    if (!Self->FrameRecording.has_value()) {
        return;
    }
    if (Self->FrameRecording->ReplacedView.has_value()) {
        const u32 CutSerial = Self->ViewerCamera.CutSerial;
        Self->ViewerCamera = *Self->FrameRecording->ReplacedView;
        Self->ViewerCamera.CutSerial = CutSerial + 1u;
    }
    Self->FrameRecording.reset();
}

u64 Runtime::StepFrames(u64 FrameCount) {
    u64 Executed = 0;
    for (u64 Index = 0; Index < FrameCount; ++Index) {
        const core::Result<FrameEnd> Ended = StepFrame();
        if (!Ended || *Ended == FrameEnd::Quit) {
            break;
        }
        ++Executed;
    }
    return Executed;
}

core::Result<RuntimeStats> Runtime::Run() {
    while (!Self->PlatformLayer.ShouldQuit()) {
        if (Self->Config.MaxFrames > 0 && Self->Stats.FramesExecuted >= Self->Config.MaxFrames) {
            break;
        }
        core::Result<FrameEnd> Ended = StepFrame();
        if (!Ended) {
            return core::Fail(std::move(Ended).error());
        }
        if (*Ended == FrameEnd::Quit) {
            break;
        }
    }

    return Self->Stats;
}

void Runtime::Impl::RunFrameHooks(FrameHookPoint Point, const FrameContext& Context) {
    const bool WasInRenderSync = InRenderSync;
    if (Point == FrameHookPoint::BeforeRender) {
        InRenderSync = true;
    }
    const std::vector<FrameHookEntry> Copy = FrameHooks;
    for (const FrameHookEntry& Entry : Copy) {
        if (Entry.Point == Point && Entry.Hook) {
            Entry.Hook(Context);
        }
    }
    InRenderSync = WasInRenderSync;
}

}  // namespace plana::runtime
