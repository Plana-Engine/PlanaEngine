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
class AiAgentInstaller;
class EditorCommandRegistry;
}  // namespace plana::agent

namespace plana::runtime {
class GameLibrary;
}

namespace plana::editor {

struct EditorConfig {
    bool ConnectAiChatAtStart = false;
    bool StartPaused = false;
    std::string AiChatStateDirectory;
    // Downloads the AI chat's agents; null = from the internet into ai_agents beside the program.
    std::shared_ptr<agent::AiAgentInstaller> AiAgents;
    // Keep the edits not saved yet in a file beside the AI chat's state, for the next start after a crash.
    bool AutosaveUnsavedEdits = false;
    // Start this program again when it crashes, once per crash: a restarted run that crashes soon stays closed.
    bool RelaunchAfterCrash = false;
    // The run this one was started for by RelaunchAfterCrash.
    std::optional<u32> CrashedProcessId;
    // The run before a rebuild and restart hung while it quit and had to be stopped.
    bool StoppedRestartedProcess = false;
    // Where this person's Editor Preferences are kept, outside any project; empty = they last for this session only.
    std::string PreferencesFile;
    // This person's system languages, best first; the Editor starts in the first one it has.
    std::vector<std::string> OsLanguages;
    // The agent server's port, which a rebuild-and-restart keeps; 0 = none.
    u16 AgentPort = 0;
    std::string ProjectRegistryPath;
    std::string EditorExecutablePath;
    // The DLL the running game module comes from; null when the game is linked into the executable.
    runtime::GameLibrary* GameLibrary = nullptr;
};

// The preferences file in this person's own application data; empty when the system names no such folder.
[[nodiscard]] std::string GetDefaultPreferencesFile();

enum class EditorPlayState : u8 {
    Editing,
    Playing,
    Paused,
};

// One Editor key: its name in the preferences file, the key it has now ("" = none) and what it does.
struct ShortcutInfo {
    std::string Name;
    std::string Keys;
    std::string Action;
};

// The Editor attached to a plana::runtime::Runtime: its panels are a plana::ui screen (EditorShell) drawn over the
// window, with the 3D view in it. It runs engine commands through the registry the agents also use.
class EditorSession {
public:
    struct ImplState;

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

    [[nodiscard]] EditorPlayState GetPlayState() const noexcept;
    [[nodiscard]] bool IsPreferencesOpen() const noexcept;
    [[nodiscard]] bool IsProjectSettingsOpen() const noexcept;
    [[nodiscard]] bool IsHelpOpen() const noexcept;
    void FocusViewport() noexcept;
    [[nodiscard]] bool IsViewportFocused() const noexcept;
    [[nodiscard]] bool IsImmersive() const noexcept;
    // Where a node of the Editor shell (engine://editor/ui/shell.ui.json) is on screen, by its name; nothing while
    // it is hidden (a closed menu, a tab that is not selected).
    [[nodiscard]] std::optional<ui::UiNodeRect> FindShellNode(std::string_view Name) const;
    // The status bar's text.
    [[nodiscard]] std::string GetStatusText() const;
    // Says in the status bar how something outside the Editor went.
    void ShowOutcome(const core::Result<std::string>& Outcome);
    [[nodiscard]] std::vector<ShortcutInfo> ListShortcuts() const;

    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const;
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const;
    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);

    // Opens the scene in an Editor of its game; this one closes once that one shows it.
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath);
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule);

    [[nodiscard]] u64 GetBuiltFrames() const noexcept;
    [[nodiscard]] usize CountShownPrefabThumbnails() const noexcept;
    void BringContentBrowserToFront() noexcept;
    [[nodiscard]] bool IsContentBrowserShown() const noexcept;
    [[nodiscard]] bool HasListedContentFiles() const noexcept;
    [[nodiscard]] u64 GetSavedOperationsCount() const noexcept;
    [[nodiscard]] bool IsAiChatConnected() const noexcept;

private:
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::editor
