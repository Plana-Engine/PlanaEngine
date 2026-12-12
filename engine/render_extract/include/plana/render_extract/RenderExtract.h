#pragma once

// plana::render_extract: the world as the renderer draws it this frame (render::RenderScene). The render module knows
// no world; this module reads the world (and what physics, animation, gameplay and particles computed) and hands the
// renderer one read-only snapshot per frame, like Bevy's extract step.
// Where code goes: it reads world components -> render_extract; it only draws a RenderScene on the GPU -> render (which
// cannot include world: the module DAG refuses it).
//   render_extract.camera_lens (Input): gives every DepthOfField camera its focus pull state, in the fixed tick because
//   a per-frame stage may not add components (render_extract.camera_focus updates it every rendered frame).
//   render_extract.camera_focus (FrameUpdate): advances every DepthOfFieldRuntimeComponent's smoothed focus distance
//   once per rendered frame (a camera cut snaps it).
//   render_extract.view (Extract, first): the active camera and where this frame draws it (FrameViewState), and where
//   the debug systems after it see from (world::DebugDrawBuffer::GetViewOrigin).
//   render_extract.extract (Extract, last): the scene of this frame to the renderer, with the debug lines the Extract
//   debug systems queued (world::DebugDrawParams); without a renderer only the debug draw ages.

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::render_extract {

// The viewer camera (Runtime::SetViewerCameraEnabled): a free-fly view the runtime keeps apart from the world, so the
// scene file, the simulation, its hash and replays never see it. Runtime::Impl owns it.
struct ViewerCameraState {
    bool Enabled = false;
    // Pose taken from the drawn active camera since the scene opened. render_extract.extract places it on the first
    // frame it is drawn; opening another scene clears it, reopening the same one (DevTools Stop) keeps it.
    bool Placed = false;
    std::string ScenePath;
    world::TransformComponent Pose;
    // How the free-fly controls move it (Runtime::ApplyFreeCameraInput).
    world::FreeFlyCameraComponent Controls;
    // Bumped each time it is placed, so the jump is a camera cut (render::RenderScene::CameraCutKey).
    u32 CutSerial = 0;
};

// What a render scene extraction may change besides building the snapshot. Only the presented frame
// (render_extract.extract) commits motion history and ages debug primitives; captures and tools leave both.
struct RenderExtractOptions {
    // Make this extraction the previous frame for the next one's TAA motion vectors.
    bool CommitMotionHistory = false;
    // Count down timed debug draw primitives (DebugDrawBuffer::EndFrame).
    bool AgeDebugPrimitives = false;
    // Block until pending asset loads used by the scene finish.
    bool WaitForAssets = false;
    // Draw transforms and the camera blended between the previous and the latest tick by FrameTime::
    // InterpolationAlpha (the per-frame extraction). Off: the latest tick as is (captures, thumbnails).
    bool InterpolateBetweenTicks = false;
};

// The active camera and where the frame draws it, as render_extract.view resolved them for render_extract.extract.
struct FrameViewState {
    // FrameTime::InterpolationAlpha for the per-frame extraction, 1 (the latest tick as is) for a capture.
    f64 InterpolationAlpha = 1.0;
    world::EntityId CameraEntity{};
    // Where the active camera is drawn; nullopt without one.
    std::optional<world::GlobalTransformComponent> DrawnGameCamera;
    // The camera is drawn away from its blend between ticks (a rig's look turned ahead of the ticks): its ChildOf
    // descendants hang on it as drawn.
    bool CameraDrawnAhead = false;
};

// The runtime's settings the extraction reads, fixed once the runtime is initialized (from RuntimeConfig).
struct RenderExtractConfig {
    // Frames run on the deterministic headless clock: they wait for their assets, so every run draws the same, and
    // the free-fly camera moves in ticks too.
    bool DeterministicClock = false;
    // The fixed tick's step in seconds (the scene's DeltaSec outside the per-frame extraction).
    f64 FixedTimestepSec = 0.0;
};

// The render extraction's engine service (plana/world/EngineService.h): what it reads that is not world state (the
// runtime's config, frame counts, the renderer it hands the scene to) and the caches it keeps between frames (TAA
// motion history, color LUTs, models already reported). Runtime::Impl owns it; the references point into
// Runtime::Impl.
class RenderExtractor {
public:
    static constexpr std::string_view ServiceName = "RenderExtractor";

    struct Sources {
        // Replaced as a whole when the runtime initializes, never mutated in place.
        const RenderExtractConfig& Config;
        const platform::VirtualFileSystem& Vfs;
        // RuntimeStats::FramesExecuted, SimTicksExecuted (the tick the world state is from) and
        // HotReloadEventsApplied (a LUT file is read again after a hot reload).
        const u64& FramesExecuted;
        const u64& SimTicksExecuted;
        const u64& HotReloadEventsApplied;
        const platform::Platform& PlatformLayer;
        const std::unique_ptr<render::Renderer>& RendererLayer;
        // Runtime::SetMaterialOverrides; replaced, never mutated in place.
        const std::shared_ptr<const render::MaterialOverrideMap>& MaterialOverrides;
        const bool& FreeCameraEnabled;
        // Placed (and only placed) by the extraction; flown by Runtime::ApplyFreeCameraInput.
        ViewerCameraState& ViewerCamera;
        // Look input the next tick will take (Runtime::Impl::PendingRigLook): the camera drawn between ticks turns by
        // it.
        const core::Vec2& PendingRigLook;
    };

    explicit RenderExtractor(const Sources& InSources)
        : From(InSources) {}

    // The components and tuning resource this module reads: the look components (Toon, Fog, PostProcess) and
    // RenderTuningParams.
    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] const Sources& GetSources() const noexcept {
        return From;
    }
    // The renderer is up: render_extract.extract hands it a scene every frame.
    [[nodiscard]] bool IsGraphicsActive() const noexcept {
        return From.RendererLayer != nullptr && From.RendererLayer->IsInitialized();
    }
    // Frames on the deterministic headless clock wait for their assets, so every run draws the same.
    [[nodiscard]] bool WaitsForAssets() const noexcept {
        return From.Config.DeterministicClock;
    }
    void SubmitToRenderer(render::RenderScene Scene) const {
        From.RendererLayer->SetRenderScene(std::move(Scene));
    }

    // A capture outside the frame (Runtime::BuildWorldRenderScene runs the Extract stage alone): the next
    // render_extract.extract builds the scene with Options and keeps it for EndCapture instead of handing it to the
    // renderer.
    void BeginCapture(const RenderExtractOptions& Options) noexcept {
        CaptureOptions = Options;
        CapturedScene.reset();
    }
    // The scene the capture built (nullopt when the Extract stage did not run), and the next run draws the frame
    // again.
    [[nodiscard]] std::optional<render::RenderScene> EndCapture() noexcept {
        CaptureOptions.reset();
        return std::exchange(CapturedScene, std::nullopt);
    }
    // render_extract.extract: the options of the capture in progress, if one is.
    [[nodiscard]] const std::optional<RenderExtractOptions>& GetCaptureOptions() const noexcept {
        return CaptureOptions;
    }
    void KeepCapturedScene(render::RenderScene Scene) noexcept {
        CapturedScene = std::move(Scene);
    }

    // Written by render_extract.view, read by render_extract.extract in the same Extract stage run.
    FrameViewState FrameView;
    // Previous presented frame's transforms / palettes / morph weights for TAA motion vectors.
    render::MotionHistoryCache MotionHistory;
    RenderLookLutCache LookLutCache;
    // Skinned models already reported as drawn by a Mesh without a SkinnedMesh, so the error is logged once per model,
    // not every frame.
    std::unordered_set<std::string> ReportedUnskinnedModels;

private:
    Sources From;
    std::optional<RenderExtractOptions> CaptureOptions;
    std::optional<render::RenderScene> CapturedScene;
};

// The systems listed at the top of this file; the runtime's stage table orders them.
[[nodiscard]] core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems);

}  // namespace plana::render_extract
