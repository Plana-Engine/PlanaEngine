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

namespace plana::devtools {

// The "Content Browser" DevTools window: the prefabs of the game as tiles, and those of the engine (engine://) when
// "Show engine content" is ticked (off at start: the engine's sample and test scenes bring many prefabs). A tile dragged onto the
// 3D viewport spawns that prefab where the view ray hits the world, through the agent's prefab_spawn (one edit command
// for people and agents, AGENTS.md rule `shared-editor-commands`). Each tile shows a thumbnail: a PNG in
// captures/thumbnails named by the prefab and its content hash, rendered when missing by a headless copy of this
// program (agent prefab_thumbnail in engine://scenes/prefab_thumbnail.scene.json), one prefab at a time. Editing a
// prefab changes its hash, so the next Refresh renders it again.
class ContentBrowserPanel {
public:
    // RendererPath: the program run headless to render thumbnails (empty = this executable).
    ContentBrowserPanel(runtime::Runtime& InRuntime, rhi::SamplerHandle InThumbnailSampler, std::string RendererPath);
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    // While Open, thumbnails keep rendering even when the window is a hidden tab.
    void Draw(bool* Open);
    [[nodiscard]] usize CountShownThumbnails() const noexcept;
    // Brings the window to the front on the next Draw (selects its tab when docked behind another window).
    void BringToFront() noexcept;
    // The last Draw showed the window's contents: open, and its tab is the selected one.
    [[nodiscard]] bool IsShowingContents() const noexcept;
    // Call right after the viewport image: accepts a prefab tile dropped on it. ImageMin/ImageSize are the image's
    // screen rectangle.
    void AcceptViewportDrop(f32 ImageMinX, f32 ImageMinY, f32 ImageWidth, f32 ImageHeight);

private:
    enum class ThumbnailState : u8 { Waiting, Rendering, Ready, Failed };
    struct Thumbnail {
        ThumbnailState State = ThumbnailState::Waiting;
        // Physical path of the cached PNG; empty when the prefab cannot be read.
        std::string ImagePath;
        rhi::TextureHandle Texture{};
        u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    };

    void Refresh();
    void SpawnAtViewportPoint(const world::PrefabPath& Prefab, f32 NdcX, f32 NdcY);
    // Loads ready PNGs and keeps one render process going for the next missing thumbnail.
    void UpdateThumbnails();
    void StartThumbnailRender(const world::PrefabPath& Prefab, Thumbnail& Entry);
    [[nodiscard]] bool UploadThumbnail(Thumbnail& Entry);
    void ReleaseThumbnail(Thumbnail& Entry);

    runtime::Runtime* RuntimePtr = nullptr;
    rhi::SamplerHandle ThumbnailSampler{};
    std::string ThumbnailRendererPath;
    std::unique_ptr<agent::AgentDispatcher> Dispatcher;
    std::vector<world::PrefabPath> Prefabs;
    std::map<std::string, Thumbnail, std::less<>> Thumbnails;
    std::unique_ptr<platform::ChildProcess> RenderProcess;
    std::string RenderingPrefab;
    bool Listed = false;
    bool ShowEngineContent = false;
    bool FrontRequested = false;
    bool ShowingContents = false;
    // Result of the last spawn, shown under the tiles.
    std::string StatusLine;
};

}  // namespace plana::devtools
