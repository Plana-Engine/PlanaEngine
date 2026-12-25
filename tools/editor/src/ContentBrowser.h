#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "FileWindow.h"
#include "ShellPanel.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/Device.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Prefab.h"

namespace plana::agent {
class EditorCommandRegistry;
}

namespace plana::platform {
class ChildProcess;
}

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

class EditorShell;

// One Content Browser tile: the prefab's path (dragged, shown as tooltip), its name, the texture name of its
// thumbnail once rendered (UiWorld::SetTexture) and the mark shown until then ("?", "...").
struct EditorContentItem {
    std::string Path;
    std::string Label;
    std::string Texture;
    std::string Mark;
    // String key of what the file is and the panel style of its color strip.
    std::string Kind = "editor.asset.prefab";
    std::string KindStyle = "editor_asset_prefab";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorContentResource {
    static constexpr std::string_view ResourceName = "EditorContent";

    std::vector<EditorContentItem> Tiles;
    // String key of the line shown when no prefab is listed.
    std::string Note = "editor.field.empty";
    std::string Status;
    bool ShowEngine = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where the 3D view's ray through (NdcX, NdcY) hits the scene, or a few meters ahead when it hits nothing; nothing
// without a renderer. Dropped prefabs and the Create menu's entities go there.
[[nodiscard]] std::optional<core::WorldPosition64> FindViewportPoint(
    runtime::Runtime& TargetRuntime,
    f32 NdcX,
    f32 NdcY
);

// The Content Browser page: one tile per prefab and particle effect (thumbnail rendered by a child Editor process,
// name, path as tooltip) that a person drags onto the 3D Viewport to spawn it there.
class ContentBrowserPanel {
public:
    [[nodiscard]] static ShellPanel DescribePanel();

    ContentBrowserPanel(
        agent::EditorCommandRegistry& InCommands,
        rhi::SamplerHandle InThumbnailSampler,
        std::string ExecutablePath
    );
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    // Renders missing thumbnails one at a time and writes the page's tiles into Shell; Shown: its tab is selected.
    void Update(bool Shown, EditorShell& Shell, f64 FrameDeltaSec);
    // The page's Refresh button, "Show engine content" checkbox and tiles (a double click opens the file).
    void RunAction(const ui::UiRequestedAction& Action);
    // Opens a prefab or an effect in its own Editor window; the status says when it cannot.
    void OpenFileWindow(const std::string& Path);
    [[nodiscard]] const std::string& GetStatus() const noexcept {
        return StatusLine;
    }
    // Lists the files again (after an import adds one).
    void Refresh();
    [[nodiscard]] usize CountShownThumbnails() const noexcept;
    [[nodiscard]] bool IsShowingContents() const noexcept;
    // Spawns the prefab or the effect where the 3D view's ray through (NdcX, NdcY) hits the scene, or a few meters
    // ahead.
    void SpawnAtViewportPoint(const std::string& Path, f32 NdcX, f32 NdcY);

private:
    enum class ThumbnailState : u8 { Waiting, Rendering, Ready, Failed };
    struct Thumbnail {
        ThumbnailState State = ThumbnailState::Waiting;
        std::string ImagePath;
        u64 ContentHash = 0;
        rhi::TextureHandle Texture{};
        u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    };

    void ClickTile(usize Index);
    [[nodiscard]] bool HasChangedPrefab() const;
    void UpdateThumbnails();
    void StartThumbnailRender(const std::string& Path, Thumbnail& Entry);
    [[nodiscard]] bool UploadThumbnail(Thumbnail& Entry);
    void ReleaseThumbnail(Thumbnail& Entry);

    agent::EditorCommandRegistry& Commands;
    runtime::Runtime* RuntimePtr = nullptr;
    rhi::SamplerHandle ThumbnailSampler{};
    std::string EditorExecutablePath;
    // The prefabs, then the particle effects.
    std::vector<std::string> Files;
    std::map<std::string, Thumbnail, std::less<>> Thumbnails;
    std::unique_ptr<platform::ChildProcess> RenderProcess;
    std::string RenderingFile;
    std::string RenderingImagePath;
    bool Listed = false;
    bool ShowEngineContent = false;
    bool ShowingContents = false;
    std::string StatusLine;
    FileWindows Windows;
    f64 NowSec = 0.0;
    std::string ClickedPath;
    f64 ClickedAtSec = 0.0;
};

}  // namespace plana::editor
