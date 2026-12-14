#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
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
}

namespace plana::rhi {
class Device;
}

namespace plana::render {

struct RenderFrameStats {
    u32 DrawCalls = 0;
    u32 InstancesSubmitted = 0;
    u32 IndirectDrawMaxCount = 0;
    u32 ShadowCascadesRendered = 0;
    u32 TrianglesSubmitted = 0;
    u32 DebugLinesSubmitted = 0;
    u32 OverlayDrawCalls = 0;
    usize UploadedAssetBytes = 0;
    f64 GpuFrameTimeMs = 0.0;

    // Toon character rendering & cinematic post-processing
    u32 ToonInstances = 0;
    u32 OutlineInstances = 0;
    u32 HairStencilInstances = 0;
    u32 SeeThroughDraws = 0;
    u32 BloomMipsRendered = 0;
    u32 BloomDiffusionMipsRendered = 0;
    bool DepthPrepassRendered = false;
    // Screen-space AO and/or sun contact shadows ran this frame.
    bool ScreenOcclusionRendered = false;
    // Screen-space reflections ran this frame.
    bool ScreenReflectionsRendered = false;
    bool DepthOfFieldRendered = false;
    bool MotionBlurRendered = false;
    bool ColorGradingApplied = false;

    // Clustered local lights
    u32 LocalLights = 0;
    u32 LightClustersNonEmpty = 0;
    u32 MaxLightsPerCluster = 0;
    f32 AverageLightsPerCluster = 0.0f;
    u32 LocalShadowTiles = 0;
    // Volumetric fog: froxel cells evaluated and spot beams drawn this frame (0 when fog is off).
    u32 VolumetricFroxels = 0;
    u32 VolumetricBeams = 0;
    // Particle slots the GPU simulated, sorted and drew this frame (live particles: GetParticleLiveCounts).
    u32 Particles = 0;
    u32 ParticleEmitters = 0;
    // Reflection probes used for shading, whether one was captured this frame, and captures since startup.
    u32 ReflectionProbes = 0;
    bool ReflectionProbeCaptured = false;
    u32 ReflectionProbeCaptures = 0;
    // Depth pyramid occlusion culling ran this frame. The counts come from the GPU two frames back (the frame that last
    // used this frame's ring slot): main view instances in the frustum but hidden, and instances only the late phase
    // drew.
    bool OcclusionCullingRan = false;
    u32 OcclusionCulledInstances = 0;
    u32 OcclusionLateInstances = 0;
};

// Live particles of one RenderParticleEmitter (by Key) as the GPU counted them two frames back.
struct RenderParticleLiveCount {
    u64 Key = 0;
    u32 Live = 0;
};

// Outcome of Renderer::ReloadShaders() (shader Hot Reload).
struct ShaderReloadResult {
    bool Success = false;
    // Compiler / pipeline diagnostics of a failed reload; empty on success.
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
    asset::AssetManager* Assets = nullptr;
};

// The two 2D draw lists of a frame. Game: the game UI, drawn on the game image (the window, or the DevTools viewport
// texture in viewport composition mode), in that image's pixels. Tools: DevTools, drawn last over the whole window.
// A game UI image the renderer holds (Renderer::ResolveUiImage).
struct UiImageTextureInfo {
    u32 BindlessTextureIndex = core::UiNoTexture;
    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
};

enum class UiDrawLayer : u8 {
    Game,
    Tools,
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    [[nodiscard]] bool Initialize(const RendererConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] asset::AssetManager* GetAssetManager() const noexcept;

    [[nodiscard]] GpuAssetCache& GetGpuAssetCache() noexcept;
    [[nodiscard]] const GpuAssetCache& GetGpuAssetCache() const noexcept;

    void SetRenderScene(RenderScene Scene);
    // Camera of the scene last set (what the viewport shows), aspect ratio filled in.
    [[nodiscard]] const CameraData& GetRenderCamera() const noexcept;
    // Live particles per emitter from the latest GPU readback (emitters the GPU has not counted yet are missing).
    [[nodiscard]] const std::vector<RenderParticleLiveCount>& GetParticleLiveCounts() const noexcept;

    // Submits one layer's 2D draw list for the next frame (each frame draws the lists submitted since the last).
    void SetUiDrawList(UiDrawLayer Layer, core::UiDrawList DrawList);
    // A one-channel texture the game UI samples (its glyph atlas), kept until the renderer shuts down. Returns its
    // bindless index for UiDrawCommand::BindlessTextureIndex, or core::UiNoTexture when the GPU refuses it.
    [[nodiscard]] u32 CreateUiTexture(u32 Width, u32 Height);
    // Replaces every pixel (Width x Height bytes, rows top to bottom) of a texture CreateUiTexture made.
    [[nodiscard]] bool UploadUiTexture(u32 BindlessTextureIndex, std::span<const u8> Pixels);
    // The game UI's image at a cooked texture key (a 2D RGBA8 or BC7 texture), loaded and uploaded on first use and
    // kept until the renderer shuts down; nullopt when it cannot load (logged once).
    [[nodiscard]] std::optional<UiImageTextureInfo> ResolveUiImage(std::string_view CookedTextureKey);

    // Enables docked viewport composition: 3D scene renders into an offscreen Bindless viewport
    // texture (GetViewportBindlessTextureIndex) while the UI draw list renders the full DevTools UI.
    void SetViewportCompositionMode(bool Enabled) noexcept;
    [[nodiscard]] bool IsViewportCompositionMode() const noexcept;
    void SetViewportSize(u32 Width, u32 Height) noexcept;
    [[nodiscard]] u32 GetViewportWidth() const noexcept;
    [[nodiscard]] u32 GetViewportHeight() const noexcept;
    [[nodiscard]] u32 GetViewportBindlessTextureIndex() const noexcept;

    // Highlights the entity matching EntityId (EntityId::Pack64(), 0 = none) with a silhouette
    // outline in the 3D viewport.
    void SetSelectedEntityId(u64 EntityId) noexcept;

    // Executes Render Graph v2 and submits Vulkan 1.3 commands (plus Swapchain blit/present or
    // offscreen readback when requested).
    [[nodiscard]] bool RenderFrame(bool CaptureFrame = false);

    [[nodiscard]] bool CaptureOffscreenImage(ImageRgba8& OutImage);

    [[nodiscard]] u32 GetTargetWidth() const noexcept;
    [[nodiscard]] u32 GetTargetHeight() const noexcept;
    [[nodiscard]] const RenderFrameStats& GetLastFrameStats() const noexcept;

    [[nodiscard]] rhi::Device& GetDevice() noexcept;
    [[nodiscard]] const rhi::Device& GetDevice() const noexcept;
    [[nodiscard]] const RenderGraph& GetLastRenderGraph() const noexcept;

    // Shader Hot Reload: directory the renderer compiles its .slang sources from (empty before Initialize).
    [[nodiscard]] std::string GetShaderDirectory() const;
    // Recompiles every shader and rebuilds every pipeline. Swaps the whole set in only when everything succeeded
    // (the old handles go to the device's deferred deletion queue); on any failure nothing changes and the
    // diagnostics are kept for Inspect()["shader_hot_reload"].
    ShaderReloadResult ReloadShaders();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
