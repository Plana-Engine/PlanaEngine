#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/rhi/Device.h"
#include "plana/world/Prefab.h"

namespace plana::agent {
class AgentDispatcher;
}

namespace plana::platform {
class ChildProcess;
}

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

class ContentBrowserPanel {
public:
    ContentBrowserPanel(
        runtime::Runtime& InRuntime,
        agent::AgentDispatcher& InEditCommands,
        rhi::SamplerHandle InThumbnailSampler,
        std::string RendererPath
    );
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    // Shown: the panel's tab is selected and the next ImGui window is placed on its page.
    void Draw(bool Shown);
    [[nodiscard]] usize CountShownThumbnails() const noexcept;
    [[nodiscard]] bool IsShowingContents() const noexcept;
    void AcceptViewportDrop(f32 ImageMinX, f32 ImageMinY, f32 ImageWidth, f32 ImageHeight);

private:
    enum class ThumbnailState : u8 { Waiting, Rendering, Ready, Failed };
    struct Thumbnail {
        ThumbnailState State = ThumbnailState::Waiting;
        std::string ImagePath;
        rhi::TextureHandle Texture{};
        u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    };

    void Refresh();
    void SpawnAtViewportPoint(const core::PrefabPath& Prefab, f32 NdcX, f32 NdcY);
    void UpdateThumbnails();
    void StartThumbnailRender(const core::PrefabPath& Prefab, Thumbnail& Entry);
    [[nodiscard]] bool UploadThumbnail(Thumbnail& Entry);
    void ReleaseThumbnail(Thumbnail& Entry);

    runtime::Runtime* RuntimePtr = nullptr;
    rhi::SamplerHandle ThumbnailSampler{};
    std::string ThumbnailRendererPath;
    agent::AgentDispatcher* EditCommands = nullptr;
    std::vector<core::PrefabPath> Prefabs;
    std::map<std::string, Thumbnail, std::less<>> Thumbnails;
    std::unique_ptr<platform::ChildProcess> RenderProcess;
    std::string RenderingPrefab;
    bool Listed = false;
    bool ShowEngineContent = false;
    bool ShowingContents = false;
    std::string StatusLine;
};

}  // namespace plana::editor
