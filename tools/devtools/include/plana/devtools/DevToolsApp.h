#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/devtools/SceneHandoff.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {
class RebuildRestartSwitch;
}

namespace plana::devtools {

struct DevToolsConfig {
    bool EnableDocking = true;
    bool ShowSceneHierarchy = true;
    bool ShowInspector = true;
    bool ShowTuning = true;
    bool ShowDiagnostics = true;
    // Prefab tiles; drag one onto the 3D viewport to spawn it there. Docked as a tab next to Diagnostics.
    bool ShowContentBrowser = true;
    // AI chat window: a local AI coding agent (Claude Code, Codex, Gemini CLI...) connected to this engine's MCP
    // bridge. Shown from the start, docked next to Diagnostics.
    bool ShowAiChat = true;
    // Start the AI agent as soon as DevTools opens. The plana executable turns it on; tests leave it off so they never
    // launch a real agent.
    bool ConnectAiChatAtStart = false;
    // Open like an editor: the simulation starts paused, and every scene DevTools loads or creates opens paused too,
    // until the person presses Play (F5). The plana executable turns it on; tests leave it off so their worlds run.
    bool StartPaused = false;
    // Folder for agents.json, the saved conversation, undo copies and restart files. Empty =
    // `<executable directory>/ai_chat`.
    std::string AiChatStateDirectory;
    // Game project registry used for scene handoff (cmake/PlanaGameProject.cmake). Empty = `projects.json`
    // next to the running executable.
    std::string ProjectRegistryPath;
    // Font file that fills glyphs the default UI font lacks. Empty = the system's Korean font, if it has one.
    std::string GlyphFontPath;
    // Program that renders Content Browser thumbnails (run headless with plana's command line). Empty = this
    // executable, which is right for plana and every game executable; tests name the plana CLI.
    std::string ThumbnailRendererPath;
};

// What the Menu Bar shows next to Play / Pause / Stop, so pausing and stopping never look alike.
enum class DevToolsPlayState : u8 {
    // The scene as opened (or after Stop), not played yet: the viewport has no border.
    Editing,
    // The game runs: green viewport border.
    Playing,
    // Played, then paused (F5, or a step): amber viewport border. Stop goes back to Editing.
    Paused,
};

// One row of the Shortcuts window (F1, Help > Shortcuts).
struct ShortcutInfo {
    // "DevTools", "View", "Window" or "Input: <context>" (live game input bindings).
    std::string Group;
    // "Ctrl+S", "F5", "KeyW", "LeftShift / GamepadRightShoulder".
    std::string Keys;
    std::string Action;
};

// Instance-owned Dear ImGui DevTools session attached to a plana::runtime::Runtime.
// Strictly isolates <imgui.h>, <imgui_impl_sdl3.h>, and <SDL3/SDL.h> inside DevToolsApp.cpp and
// renders 100% through core::UiDrawList + Bindless Viewport Texture without raw Vk*.
class DevToolsSession {
public:
    DevToolsSession();
    ~DevToolsSession();

    DevToolsSession(const DevToolsSession&) = delete;
    DevToolsSession& operator=(const DevToolsSession&) = delete;

    [[nodiscard]] bool Initialize(runtime::Runtime& TargetRuntime, const DevToolsConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void SelectEntity(world::EntityId Entity) noexcept;
    [[nodiscard]] world::EntityId GetSelectedEntity() const noexcept;

    void SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept;
    [[nodiscard]] std::string GetScenePath() const;
    void InjectSaveShortcutInput() noexcept;
    // Presses F1 for the next frame, as a user would to open or close the Shortcuts window.
    void InjectShortcutsWindowKey() noexcept;
    // Presses Shift+F5 (Stop) for the next frame.
    void InjectStopKey() noexcept;
    [[nodiscard]] DevToolsPlayState GetPlayState() const noexcept;
    [[nodiscard]] bool IsShortcutsWindowOpen() const noexcept;
    // Viewport focus (Unreal Play In Editor, Unity Game view): the person's keyboard and mouse reach the game only
    // while the 3D Viewport has focus. A click on the viewport gives it; Esc, a click on another DevTools
    // window or a text box taking the keyboard returns it to DevTools. Starts without focus. Input injected through
    // Platform::InjectInput (AI agent, tests) reaches the game either way.
    void FocusViewport() noexcept;
    [[nodiscard]] bool IsViewportFocused() const noexcept;
    // Presses Esc for the next frame, as a person would to take the input back from the game.
    void InjectReleaseViewportFocusKey() noexcept;
    // Immersive mode (F11, Unreal's term): the game view fills the window, which goes full screen, and the menu bar
    // and every DevTools panel hide; F11 again brings them back and restores the window. Starts off.
    [[nodiscard]] bool IsImmersive() const noexcept;
    // Presses F11 for the next frame, as a person would to enter or leave Immersive mode.
    void InjectImmersiveKey() noexcept;
    // False while the game holds the mouse locked (Platform::IsMouseLocked): DevTools windows then get no hover or
    // clicks from the hidden pointer. Read after a frame has run.
    [[nodiscard]] bool IsUiMouseEnabled() const noexcept;
    // The rows the Shortcuts window shows: DevTools and View keys from the tables that dispatch them, engine window
    // keys (F11 is DevTools' own while it runs), and the runtime's current input bindings.
    [[nodiscard]] std::vector<ShortcutInfo> ListShortcuts() const;

    // Scene files offered by the "Scene > Load Scene" menu: every `*.scene.json` under `engine://scenes/` and (when
    // a game content root is mounted) `game://scenes/` (subdirectories included), committed scenes first, then the
    // gitignored local-only `engine://local/scenes/...` and `game://local/scenes/...`; each group sorted.
    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const;
    // Scenes of other registered game projects (project registry `content_dir`), offered for handoff.
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const;
    // Loads a scene exactly like picking it from the "Load Scene" menu: on success the save path follows the
    // loaded file and the selection resets; on failure the current scene and save path are kept.
    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);

    // Scene handoff (see SceneHandoff.h): when ScenePath needs a game module this executable lacks, resolves the
    // registered project executable providing it, records the launch request and asks the runtime to quit.
    // The executable's entry point launches TakePendingHandoff() after a full shutdown (agent port and GPU freed).
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath);
    // Same, for a scene known to need GameModule (another project's game:// scene this process cannot read).
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule);
    [[nodiscard]] std::optional<platform::ProcessLaunchRequest> TakePendingHandoff();

    [[nodiscard]] u64 GetBuiltFrames() const noexcept;
    // Content Browser prefab tiles that show their thumbnail picture.
    [[nodiscard]] usize CountShownPrefabThumbnails() const noexcept;
    // Opens the Content Browser and brings it to the front on the next frame (its tab is docked behind Diagnostics).
    void BringContentBrowserToFront() noexcept;
    // The last frame showed the Content Browser's tiles: open, and its tab is the selected one.
    [[nodiscard]] bool IsContentBrowserShown() const noexcept;
    [[nodiscard]] u64 GetSavedOperationsCount() const noexcept;
    // The AI chat's agent is running and its conversation is open.
    [[nodiscard]] bool IsAiChatConnected() const noexcept;
    // The AI chat's rebuild-restart switch (plana/agent/AgentDispatcher.h): the host gives it to every agent
    // dispatcher it makes (--agent-port, --rpc), so they can request a rebuild and restart like the chat's AI. Null
    // before Initialize.
    [[nodiscard]] std::shared_ptr<agent::RebuildRestartSwitch> GetRebuildRestartSwitch() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::devtools
