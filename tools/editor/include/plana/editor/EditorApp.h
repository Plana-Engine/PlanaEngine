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
class RebuildRestartSwitch;
}

namespace plana::editor {

struct EditorConfig {
    bool ConnectAiChatAtStart = false;
    bool StartPaused = false;
    std::string AiChatStateDirectory;
    std::string ProjectRegistryPath;
    std::string GlyphFontPath;
    std::string ThumbnailRendererPath;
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

// Instance-owned Dear ImGui Editor session attached to a plana::runtime::Runtime.
// Strictly isolates <imgui.h>, <imgui_impl_sdl3.h>, and <SDL3/SDL.h> inside EditorApp.cpp and
// renders 100% through core::UiDrawList + Bindless Viewport Texture without raw Vk*.
class EditorSession {
public:
    EditorSession();
    ~EditorSession();

    EditorSession(const EditorSession&) = delete;
    EditorSession& operator=(const EditorSession&) = delete;

    [[nodiscard]] bool Initialize(runtime::Runtime& TargetRuntime, const EditorConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void SelectEntity(world::EntityId Entity) noexcept;
    [[nodiscard]] world::EntityId GetSelectedEntity() const noexcept;

    void SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept;
    [[nodiscard]] std::string GetScenePath() const;
    void InjectSaveShortcutInput() noexcept;
    void InjectShortcutsWindowKey() noexcept;
    void InjectStopKey() noexcept;
    [[nodiscard]] EditorPlayState GetPlayState() const noexcept;
    [[nodiscard]] bool IsShortcutsWindowOpen() const noexcept;
    void FocusViewport() noexcept;
    [[nodiscard]] bool IsViewportFocused() const noexcept;
    void InjectReleaseViewportFocusKey() noexcept;
    [[nodiscard]] bool IsImmersive() const noexcept;
    void InjectImmersiveKey() noexcept;
    void InjectFocusSelectionKey() noexcept;
    [[nodiscard]] bool IsUiMouseEnabled() const noexcept;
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
    [[nodiscard]] std::shared_ptr<agent::RebuildRestartSwitch> GetRebuildRestartSwitch() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::editor
