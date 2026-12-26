#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/landscape/LandscapeComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/CameraData.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
struct DrawnCamera;
}  // namespace plana::world

namespace plana::render_extract {

struct ViewerCameraState {
    bool Enabled = false;
    bool Placed = false;
    world::TransformComponent Pose;
    world::FreeFlyCameraComponent Controls;
    std::optional<core::Degrees> FovY;  // unset: the game camera's
    f32 ReachM = 0.0f;  // drawn at least this far, also where the game camera's far plane is nearer
    u32 CutSerial = 0;
};

struct RenderExtractOptions {
    bool CommitMotionHistory = false;
    bool AgeDebugPrimitives = false;
    bool WaitForAssets = false;
    bool InterpolateBetweenTicks = false;
    // Nothing moved since the last frame, so the same scene can be drawn over several frames without motion smear.
    bool HoldStill = false;
};

struct RenderExtractConfig {
    bool DeterministicClock = false;
    f64 FixedTimestepSec = 0.0;
};

struct DrawnTerrainTile {
    core::StringId Name;
    asset::MeshLease Mesh;
};

// One entity's Terrain. Only the tiles that an edit changes are made again.
struct DrawnTerrain {
    landscape::TerrainComponent MadeFrom;
    std::string Path;
    asset::TerrainLease Source;
    asset::TerrainAssetPtr Shown;
    asset::TextureLease Weights;
    asset::MaterialLease Material;
    std::vector<DrawnTerrainTile> Tiles;
    world::GlobalTransformComponent Place;
};

// The placement of one entity's GroundCover, kept until the component or the terrain under it changes.
struct DrawnGroundCover {
    landscape::GroundCoverComponent MadeFrom;
    asset::TerrainAssetPtr Ground;
    core::Mat4 ToGround{1.0f};
    std::shared_ptr<const render::RenderMeshCopies> Copies;
};

class RenderExtractor {
public:
    static constexpr std::string_view ServiceName = "RenderExtractor";
    static constexpr bool OutsideSimulation = true;

    struct Sources {
        const RenderExtractConfig& Config;
        const platform::VirtualFileSystem& Vfs;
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
    std::unordered_set<u64> ReportedLightSources;
    std::unordered_map<std::string, asset::MeshLease> LightSourceMeshes;
    std::unordered_map<u64, DrawnTerrain> Terrains;
    std::unordered_map<u64, DrawnGroundCover> GroundCovers;

private:
    Sources From;
    std::optional<RenderExtractOptions> CaptureOptions;
    std::optional<render::RenderScene> CapturedScene;
};

[[nodiscard]] render::CameraData MakeCameraData(const world::DrawnCamera& Drawn, f32 AspectRatio);

[[nodiscard]] core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems);

}  // namespace plana::render_extract
