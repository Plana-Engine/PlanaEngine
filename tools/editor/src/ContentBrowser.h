#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "DoubleClick.h"
#include "FileWindow.h"
#include "ShellPanel.h"
#include "ThumbnailCache.h"
#include "plana/core/JobPool.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/Device.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"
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

// One Content Browser tile: the file's path (dragged, shown as tooltip), its name and the texture name of its thumbnail
// once rendered (UiWorld::SetTexture).
struct EditorContentItem {
    std::string Path;
    std::string Label;
    std::string Texture;
    // String keys of what the file is and of the icon shown without a thumbnail, and the panel style of its color
    // strip.
    std::string Kind;
    std::string Icon;
    std::string KindStyle;
    // The panel style behind the label, which shows the picked tile.
    std::string LabelStyle = "editor_card";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorContentResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<EditorContentItem> Tiles;
    std::string Search;
    // String key of the line shown when no file is listed.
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

// The Content Browser page: one tile per file of the game (ContentKind), the game's before the engine's. A person drags
// a prefab, an effect or a model onto the 3D Viewport, and any file onto a field of Details that takes its path.
class ContentBrowserPanel {
public:
    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.content_engine"_id,
        "editor.content_search"_id,
        "editor.content_tile"_id,
    };

    ContentBrowserPanel(
        agent::EditorCommandRegistry& InCommands,
        EditorShell& InShell,
        rhi::SamplerHandle InThumbnailSampler,
        std::string ExecutablePath,
        bool InShowEngineContent,
        std::function<void(const std::string&)> InOpenScene
    );
    ~ContentBrowserPanel();

    ContentBrowserPanel(const ContentBrowserPanel&) = delete;
    ContentBrowserPanel& operator=(const ContentBrowserPanel&) = delete;

    // Takes added, deleted and changed files, renders missing thumbnails one at a time and writes the page's tiles into
    // the shell; Shown: its tab is selected. No thumbnail is rendered while the game plays.
    // Fails when the file this window loaded is open in another one.
    [[nodiscard]] core::Result<void> Update(bool Shown, f64 FrameDeltaSec);
    // The page's search, "Show engine content" checkbox and tiles (a double click opens the file).
    void RunAction(const ui::UiRequestedAction& Action);
    // Opens a scene here, and a prefab or an effect in its own Editor window; the status says when it cannot.
    void OpenFile(const std::string& Path);
    void OpenFileWindow(const std::string& Path);
    [[nodiscard]] bool IsEngineContentShown() const noexcept {
        return ShowEngineContent;
    }
    [[nodiscard]] const std::string& GetStatus() const noexcept {
        return StatusLine;
    }
    // The page says it until the next thing happens there.
    void ShowStatus(std::string Text) {
        StatusLine = std::move(Text);
    }
    [[nodiscard]] usize CountShownThumbnails() const noexcept {
        return Thumbnails.CountReady();
    }
    [[nodiscard]] bool IsShowingContents() const noexcept;
    // False from the start, and from a change of "Show engine content", until the files were looked up.
    [[nodiscard]] bool HasListedFiles() const noexcept {
        return ListedEngineContent == ShowEngineContent;
    }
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
    void ListMatches();
    void TakeReloadedContent();
    [[nodiscard]] core::Json DescribeSpawn(const std::string& Path, const core::WorldPosition64& Point) const;

    agent::EditorCommandRegistry& Commands;
    EditorShell& Shell;
    runtime::Runtime* RuntimePtr = nullptr;
    ThumbnailCache Thumbnails;
    std::vector<std::string> Files;
    // Those the search matches, in the order of the tiles.
    std::vector<std::string> Listed;
    std::string Search;
    std::function<void(const std::string&)> OpenScene;
    u64 SeenManifestRevision = 0;
    std::map<std::string, std::weak_ptr<const world::PrefabTemplate>, std::less<>> SeenTemplates;
    std::shared_ptr<FileScan> Scan;
    core::JobHandle ScanJob;
    // On the NowSec clock.
    f64 NextScanSec = 0.0;
    bool ShowEngineContent;
    std::optional<bool> ListedEngineContent;
    bool ShowingContents = false;
    std::string StatusLine;
    FileWindows Windows{Shell};
    f64 NowSec = 0.0;
    DoubleClick TileClicks;
    std::string Picked;
};

}  // namespace plana::editor
