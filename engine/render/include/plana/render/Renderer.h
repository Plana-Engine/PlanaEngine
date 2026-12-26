#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/RenderGraph.h"
#include "plana/render/RenderScene.h"

namespace plana::asset {
class AssetManager;
}

namespace plana::platform {
class Platform;
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::rhi {
class Device;
enum class FramePurpose : u8;
}  // namespace plana::rhi

namespace plana::render {

enum class FrameDraw : u8 {
    Drawn,
    // The window had no picture to draw into (minimized or changing size), so there is no new image to capture.
    Skipped,
};

struct RenderFrameStats {
    u32 DrawCalls = 0;
    u32 InstancesSubmitted = 0;
    u32 IndirectDrawMaxCount = 0;
    u32 ShadowCascadesRendered = 0;
    u32 TrianglesSubmitted = 0;
    u32 MeshCopies = 0;
    u32 DebugLinesSubmitted = 0;
    u32 OverlayDrawCalls = 0;
    usize UploadedAssetBytes = 0;

    u32 ToonInstances = 0;
    u32 OutlineInstances = 0;
    u32 HairStencilInstances = 0;
    u32 DeformedVertices = 0;
    u32 RayMeshesBuilt = 0;  // without those that only follow a new pose
    u32 SeeThroughDraws = 0;
    u32 BloomMipsRendered = 0;
    u32 BloomDiffusionMipsRendered = 0;
    bool DepthPrepassRendered = false;
    bool HairDepthRendered = false;
    bool ScreenOcclusionRendered = false;
    bool ScreenReflectionsRendered = false;
    bool DepthOfFieldRendered = false;
    bool MotionBlurRendered = false;
    bool ColorGradingApplied = false;

    u32 LocalLights = 0;
    u32 LightClustersNonEmpty = 0;
    u32 MaxLightsPerCluster = 0;
    f32 AverageLightsPerCluster = 0.0f;
    u32 LocalShadowTiles = 0;
    u32 VolumetricFroxels = 0;
    u32 VolumetricBeams = 0;
    u32 ParticleSlots = 0;
    u32 ParticleEmitters = 0;
    u32 ReflectionProbes = 0;
    bool ReflectionProbeCaptured = false;
    u32 ReflectionProbeCaptures = 0;
    bool OcclusionCullingRan = false;
    u32 OcclusionCulledInstances = 0;
    u32 OcclusionLateInstances = 0;
};

struct RenderParticleLiveCount {
    u64 Key = 0;
    u32 Live = 0;
};

struct ShaderReloadResult {
    bool Success = false;
    std::string Diagnostics{};
};

struct RendererConfig {
    u32 Width = 1280;
    u32 Height = 720;
    bool EnableValidation = true;
    bool EnableSwapchain = false;
    bool EnableVSync = true;
    bool EnableReadback = false;
    std::string ShaderSearchDirectory;
    platform::Platform* TargetPlatform = nullptr;
    const platform::VirtualFileSystem* Files = nullptr;
    asset::AssetManager* Assets = nullptr;
};

struct UiImageTextureInfo {
    u32 BindlessTextureIndex = core::UiNoTexture;
    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
};

enum class UiDrawLayer : u8 {
    Game,
    Tools,
};

// What a captured frame shows: the whole window with its tools, or only the game's view in it.
enum class CaptureSource : u8 {
    Window,
    Viewport,
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const RendererConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] GpuAssetCache& GetGpuAssetCache() noexcept;

    void SetRenderScene(RenderScene Scene);
    // Frames show the sky alone until the next SetRenderScene.
    void ClearRenderScene();
    // Loads and uploads what the scene draws with, as much as one frame affords, and draws nothing. True once all of it
    // is on the GPU; an asset that fails to load is not waited for.
    [[nodiscard]] bool PrepareSceneAssets(const RenderScene& Scene);
    // Makes the pipelines of materials' own shaders on other threads. True once all of them are there; one that fails
    // is not waited for. A shader that was not prepared holds up the frame that first draws with it.
    [[nodiscard]] bool PrepareCustomSurfaces(std::span<const std::string> ShaderPaths);
    [[nodiscard]] const CameraData& GetRenderCamera() const noexcept;
    [[nodiscard]] const std::vector<RenderParticleLiveCount>& GetParticleLiveCounts() const noexcept;

    void SetUiDrawList(UiDrawLayer Layer, core::UiDrawList DrawList);
    [[nodiscard]] u32 CreateUiTexture(u32 Width, u32 Height);
    [[nodiscard]] bool UploadUiTexture(u32 BindlessTextureIndex, std::span<const u8> Pixels);
    void DestroyUiTexture(u32 BindlessTextureIndex);
    [[nodiscard]] std::optional<UiImageTextureInfo> ResolveUiImage(std::string_view CookedTextureKey);

    void SetViewportCompositionMode(bool Enabled) noexcept;
    [[nodiscard]] bool IsViewportCompositionMode() const noexcept;
    void SetViewportSize(u32 Width, u32 Height) noexcept;
    [[nodiscard]] u32 GetViewportWidth() const noexcept;
    [[nodiscard]] u32 GetViewportHeight() const noexcept;
    [[nodiscard]] u32 GetViewportBindlessTextureIndex() const noexcept;

    void SetSelectedEntityIds(std::vector<u64> EntityIds);
    // Things that move in play leave the reflection probes as they are, so an edit of the scene asks for new ones.
    void RecaptureReflectionProbes() noexcept;

    [[nodiscard]] core::Result<FrameDraw> RenderFrame(
        bool CaptureFrame = false,
        CaptureSource Source = CaptureSource::Window
    );

    [[nodiscard]] bool ReadLastFrameImage(ImageRgba8& OutImage);

    [[nodiscard]] u32 GetTargetWidth() const noexcept;
    [[nodiscard]] u32 GetTargetHeight() const noexcept;
    [[nodiscard]] const RenderFrameStats& GetLastFrameStats() const noexcept;
    // Frames after which the image of an unchanging scene no longer shows what was drawn before. Known once one frame
    // of the scene is drawn.
    [[nodiscard]] u32 CountSettleFrames() const noexcept;
    // Leaves out the frames for light that the last call has already settled.
    [[nodiscard]] core::Result<void> RenderUntilSettled();

    [[nodiscard]] rhi::Device& GetDevice() noexcept;
    [[nodiscard]] const rhi::Device& GetDevice() const noexcept;
    [[nodiscard]] const RenderGraph& GetLastRenderGraph() const noexcept;

    [[nodiscard]] std::string GetShaderDirectory() const;
    ShaderReloadResult ReloadShaders();
    // The content paths of those with pipelines.
    [[nodiscard]] std::vector<std::string> ListCustomSurfaceShaders() const;

    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] core::Result<FrameDraw> DrawFrame(bool Capture, CaptureSource Source, rhi::FramePurpose Purpose);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
