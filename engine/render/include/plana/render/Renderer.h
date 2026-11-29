#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>

#include "plana/core/Types.h"
#include "plana/render/CameraView.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderGraph.h"

namespace plana::platform {
class Platform;
}

namespace plana::rhi {
class Device;
}

namespace plana::render {

enum class DemoSceneKind : u8 {
    RotatingCube = 0,
    Triangle = 1,
    CustomScene = 2,
    WorldScene = 2,
};

struct RenderFrameStats {
    u32 DrawCalls = 0;
    u32 TrianglesSubmitted = 0;
    u32 DebugLinesSubmitted = 0;
    f64 GpuFrameTimeMs = 0.0;
};

struct RendererConfig {
    u32 Width = 1280;
    u32 Height = 720;
    bool EnableValidation = true;
    bool EnableSwapchain = false;
    bool EnableVSync = true;
    bool EnableReadback = false;
    DemoSceneKind DemoScene = DemoSceneKind::RotatingCube;
    std::string ShaderSearchDir;
    platform::Platform* TargetPlatform = nullptr;
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Initialize(const RendererConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void SetDemoScene(DemoSceneKind Kind) noexcept;
    [[nodiscard]] DemoSceneKind GetDemoScene() const noexcept;

    // Builds deterministic RenderScene snapshot during FrameStage::RenderSync.
    void SyncDemoScene(u64 FrameIndex, u64 SimTick, f64 FixedDeltaSeconds);
    void SetRenderScene(RenderScene Scene);

    // Executes Render Graph v1 and submits Vulkan 1.3 commands (plus Swapchain blit/present or
    // offscreen readback when requested).
    bool RenderFrame(bool CaptureFrame = false);

    [[nodiscard]] bool CaptureOffscreenImage(ImageRgba8& OutImage);

    [[nodiscard]] u32 GetTargetWidth() const noexcept;
    [[nodiscard]] u32 GetTargetHeight() const noexcept;
    [[nodiscard]] const RenderFrameStats& GetLastFrameStats() const noexcept;

    [[nodiscard]] rhi::Device& GetDevice() noexcept;
    [[nodiscard]] const rhi::Device& GetDevice() const noexcept;
    [[nodiscard]] const RenderGraph& GetLastRenderGraph() const noexcept;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
