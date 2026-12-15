#pragma once

// plana::render_extract: the world as the renderer draws it this frame (render::RenderScene). The render module knows
// no world; this module reads the world (and what physics, animation and particles computed) and hands the
// renderer one read-only snapshot per frame, like Bevy's extract step.
// Where code goes: it reads world components -> render_extract; it only draws a RenderScene on the GPU -> render (which
// cannot include world: the module DAG refuses it).
//   render_extract.camera_focus (FrameUpdate): advances every DepthOfFieldRuntimeComponent's smoothed focus distance
//   once per rendered frame (a camera cut snaps it).
//   render_extract.view (Extract, after gameplay.drawn_camera): places the viewer camera, and sets where the debug
//   systems after it see from (world::DebugDrawBuffer::GetViewOrigin).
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

struct ViewerCameraState {
    bool Enabled = false;
    bool Placed = false;
    std::string ScenePath;
    world::TransformComponent Pose;
    world::FreeFlyCameraComponent Controls;
    u32 CutSerial = 0;
};

struct RenderExtractOptions {
    bool CommitMotionHistory = false;
    bool AgeDebugPrimitives = false;
    bool WaitForAssets = false;
    bool InterpolateBetweenTicks = false;
};

struct RenderExtractConfig {
    bool DeterministicClock = false;
    f64 FixedTimestepSec = 0.0;
};

class RenderExtractor {
public:
    static constexpr std::string_view ServiceName = "RenderExtractor";

    struct Sources {
        const RenderExtractConfig& Config;
        const platform::VirtualFileSystem& Vfs;
        const u64& FramesExecuted;
        const u64& SimTicksExecuted;
        const u64& HotReloadEventsApplied;
        const platform::Platform& PlatformLayer;
        const std::unique_ptr<render::Renderer>& RendererLayer;
        const std::shared_ptr<const render::MaterialOverrideMap>& MaterialOverrides;
        ViewerCameraState& ViewerCamera;
    };

    explicit RenderExtractor(const Sources& InSources)
        : From(InSources) {}

    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] const Sources& GetSources() const noexcept {
        return From;
    }
    [[nodiscard]] bool IsGraphicsActive() const noexcept {
        return From.RendererLayer != nullptr && From.RendererLayer->IsInitialized();
    }
    [[nodiscard]] bool WaitsForAssets() const noexcept {
        return From.Config.DeterministicClock;
    }
    void SubmitToRenderer(render::RenderScene Scene) const {
        From.RendererLayer->SetRenderScene(std::move(Scene));
    }

    void BeginCapture(const RenderExtractOptions& Options) noexcept {
        CaptureOptions = Options;
        CapturedScene.reset();
    }
    [[nodiscard]] std::optional<render::RenderScene> EndCapture() noexcept {
        CaptureOptions.reset();
        return std::exchange(CapturedScene, std::nullopt);
    }
    [[nodiscard]] const std::optional<RenderExtractOptions>& GetCaptureOptions() const noexcept {
        return CaptureOptions;
    }
    void KeepCapturedScene(render::RenderScene Scene) noexcept {
        CapturedScene = std::move(Scene);
    }

    render::MotionHistoryCache MotionHistory;
    RenderLookLutCache LookLutCache;
    std::unordered_set<std::string> ReportedUnskinnedModels;

private:
    Sources From;
    std::optional<RenderExtractOptions> CaptureOptions;
    std::optional<render::RenderScene> CapturedScene;
};

[[nodiscard]] core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems);

}  // namespace plana::render_extract
