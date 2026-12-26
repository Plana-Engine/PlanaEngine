#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "DoubleClick.h"
#include "FileWindow.h"
#include "ShellPanel.h"
#include "ThumbnailCache.h"
#include "plana/core/JobSystem.h"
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

namespace plana::runtime {
class Runtime;
}

#include "plana/core/StringId.h"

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
    // The panel style behind the label, which shows the picked tile.
    std::string LabelStyle = "editor_card";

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

// Where the 3D view's ray through (NdcX, NdcY) hits a drawn surface, or the ground or a few meters ahead
// when it hits nothing; nothing without a renderer. Dropped prefabs and the Create menu's entities go there.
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
    static constexpr std::array Actions = {
        "editor.content_engine"_id,
        "editor.content_tile"_id,
    };

    ContentBrowserPanel(
        agent::EditorCommandRegistry& InCommands,
        EditorShell& InShell,
        rhi::SamplerHandle InThumbnailSampler,
        std::string ExecutablePath,
        bool InShowEngineContent
    );
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    // Takes added, deleted and changed files, renders missing thumbnails one at a time and writes the page's tiles into
    // the shell; Shown: its tab is selected.
    // Fails when the file this window loaded is open in another one.
    [[nodiscard]] core::Result<void> Update(bool Shown, f64 FrameDeltaSec);
    // The page's "Show engine content" checkbox and tiles (a double click opens the file).
    void RunAction(const ui::UiRequestedAction& Action);
    // Opens a prefab or an effect in its own Editor window; the status says when it cannot.
    void OpenFileWindow(const std::string& Path);
    [[nodiscard]] bool IsEngineContentShown() const noexcept {
        return ShowEngineContent;
    }
    [[nodiscard]] const std::string& GetStatus() const noexcept {
        return StatusLine;
    }
    [[nodiscard]] usize CountShownThumbnails() const noexcept {
        return Thumbnails.CountReady();
    }
    [[nodiscard]] bool IsShowingContents() const noexcept;
    // The file clicked last while nothing outside the page was clicked since; empty = none.
    [[nodiscard]] const std::string& GetPicked() const noexcept {
        return Picked;
    }
    void RetryThumbnails() {
        Thumbnails.RetryFailed();
    }
    void ForgetPick() noexcept {
        Picked.clear();
    }
    // The uuid of what was made; nothing when it was refused, which the page says.
    [[nodiscard]] std::optional<core::Uuid> SpawnAt(const std::string& Path, const core::WorldPosition64& Point);

private:
    struct FileScan;

    void ClickTile(usize Index);
    void UpdateFiles(bool Shown);
    void ShowFoundFiles();
    void TakeReloadedPrefabs();

    agent::EditorCommandRegistry& Commands;
    EditorShell& Shell;
    runtime::Runtime* RuntimePtr = nullptr;
    ThumbnailCache Thumbnails;
    // The prefabs, then the particle effects.
    std::vector<std::string> Files;
    std::shared_ptr<FileScan> Scan;
    core::JobHandle ScanJob;
    // On the NowSec clock.
    f64 NextScanSec = 0.0;
    bool ShowEngineContent;
    bool ShowingContents = false;
    std::string StatusLine;
    FileWindows Windows{Shell};
    f64 NowSec = 0.0;
    DoubleClick TileClicks;
    std::string Picked;
};

}  // namespace plana::editor
