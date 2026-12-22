#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

namespace plana::agent {
class EditorCommandRegistry;
}

namespace plana::runtime {
class GameLibrary;
}

namespace plana::editor {

struct EditorConfig {
    bool ConnectAiChatAtStart = false;
    bool StartPaused = false;
    std::string AiChatStateDirectory;
    // The agent server's port, which a rebuild-and-restart keeps; 0 = none.
    u16 AgentPort = 0;
    std::string ProjectRegistryPath;
    std::string ThumbnailRendererPath;
    // The DLL the running game module comes from; null when the game is linked into the executable.
    runtime::GameLibrary* GameLibrary = nullptr;
};

enum class EditorPlayState : u8 {
    Editing,
    Playing,
    Paused,
};

struct ShortcutInfo {
    std::string Group;
    std::string Keys;
    std::string Action;
};

// The Editor attached to a plana::runtime::Runtime: its panels are a plana::ui screen (EditorShell) drawn over the
// window, with the 3D view in it. It runs engine commands through the registry the agents also use.
class EditorSession {
public:
    EditorSession();
    ~EditorSession();

    EditorSession(const EditorSession&) = delete;
    EditorSession& operator=(const EditorSession&) = delete;

    [[nodiscard]] bool Initialize(agent::EditorCommandRegistry& Commands, const EditorConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void SelectEntity(world::EntityId Entity) noexcept;
    // The active one of the selected entities; invalid while nothing is selected.
    [[nodiscard]] world::EntityId GetSelectedEntity() const noexcept;
    [[nodiscard]] std::span<const world::EntityId> GetSelectedEntities() const noexcept;

    void SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept;
    [[nodiscard]] std::string GetScenePath() const;
    [[nodiscard]] EditorPlayState GetPlayState() const noexcept;
    [[nodiscard]] bool IsShortcutsWindowOpen() const noexcept;
    void FocusViewport() noexcept;
    [[nodiscard]] bool IsViewportFocused() const noexcept;
    [[nodiscard]] bool IsImmersive() const noexcept;
    // Where a node of the Editor shell (engine://ui/editor/shell.ui.json) is on screen, by its name; nothing while
    // it is hidden (a closed menu, a tab that is not selected).
    [[nodiscard]] std::optional<ui::UiNodeRect> FindShellNode(std::string_view Name) const;
    [[nodiscard]] std::vector<ShortcutInfo> ListShortcuts() const;

    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const;
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const;
    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);

    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath);
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule);
    [[nodiscard]] std::optional<platform::ProcessLaunchRequest> TakePendingHandoff();

    [[nodiscard]] u64 GetBuiltFrames() const noexcept;
    [[nodiscard]] usize CountShownPrefabThumbnails() const noexcept;
    void BringContentBrowserToFront() noexcept;
    [[nodiscard]] bool IsContentBrowserShown() const noexcept;
    [[nodiscard]] u64 GetSavedOperationsCount() const noexcept;
    [[nodiscard]] bool IsAiChatConnected() const noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::editor
