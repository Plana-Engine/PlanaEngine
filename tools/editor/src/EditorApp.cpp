#include "plana/editor/EditorApp.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AiChatPanel.h"
#include "ContentBrowser.h"
#include "EditorShell.h"
#include "FieldRows.h"
#include "FocusSelection.h"
#include "PerformancePanel.h"
#include "Shortcuts.h"
#include "ViewMenu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/UiDrawList.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"

namespace plana::editor {

namespace {

constexpr std::string_view EngineLocalScenePrefix = "engine://local/scenes/";
constexpr std::string_view GameLocalScenePrefix = "game://local/scenes/";
constexpr std::string_view KeysRow = "engine://ui/editor/report_rows/keys.ui.json";

[[nodiscard]] bool IsLocalScenePath(std::string_view Path) noexcept {
    return Path.starts_with(EngineLocalScenePrefix) || Path.starts_with(GameLocalScenePrefix);
}

}  // namespace

struct EditorSession::ImplState {
    runtime::Runtime* RuntimePtr = nullptr;
    EditorConfig Config{};
    bool Initialized = false;
    u64 InputCallbackId = 0;
    u64 BeforeRenderCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};

    world::EntityId SelectedEntity{};
    bool InitialSelectionDone = false;
    // Scene Hierarchy's rows and the Inspector and Tuning lists as last shown, which the shell's row actions name.
    struct HierarchyRowSource {
        world::EntityId Entity{};
        std::string Name;
    };
    std::vector<HierarchyRowSource> HierarchySources;
    FieldRows InspectorRows;
    FieldRows TuningRows;
    struct TuningSection {
        const core::TypeDescriptor* Type;
        u64 Revision;
        bool Open;

        bool operator==(const TuningSection&) const = default;
    };
    std::vector<TuningSection> ShownTunings;
    // Components and tunings whose header a person closed; the others show their fields.
    std::set<std::string, std::less<>> ClosedSections;
    bool PlayedSinceOpen = true;
    bool WasRunning = true;
    world::DebugDrawParams HiddenDebugDraw;
    std::array<char, 256> ScenePathBuffer{};
    std::string StatusBanner = "Ready";
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    // The frame's keys, taken before the ticks and run as shortcuts with the frame's UI (OnBeforeRender).
    platform::InputFrame FrameKeys;
    std::array<ChordRepeat, EditorShortcuts.size()> ShortcutRepeats{};
    bool ShowShortcuts = false;
    bool ViewportFocused = false;
    bool Immersive = false;
    bool WindowFullScreenBeforeImmersive = false;
    // Where the 3D view was laid out in the shell; nothing while it is not shown.
    std::optional<ui::UiNodeRect> ViewportRect;

    std::unordered_set<std::string> DirtyTuningDomains;
    std::vector<std::string> LoadableScenes;
    std::vector<GameProjectScene> OtherProjectScenes;
    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    std::optional<platform::ProcessLaunchRequest> PendingHandoff;
    EditorShell Shell;
    // The shell's menus; each frame's rows answer the next frame's clicks.
    enum class ShellMenu : u8 { Scene, LoadScene, Simulation, Visualization, Show, Panels, Help, Count };
    std::array<std::vector<ShellMenuRow>, static_cast<usize>(ShellMenu::Count)> ShellMenus;
    bool WasShellMenuOpen = false;
    std::vector<ui::UiRequestedAction> PendingShellActions;
    // The modal dialog shown over the Editor (shell "dialog"), and the text of its path field.
    enum class EditorDialog : u8 { None, Stop, Handoff, LoadPath, SavePath };
    EditorDialog Dialog = EditorDialog::None;
    std::string DialogPath;
    std::unique_ptr<AiChatPanel> ChatPanel;
    // The Editor entrance to the agent edit commands (entity_patch, prefab_spawn). It has no undo journal, so a
    // person's edit never joins the AI chat's undo turn (one undo stack for both is planned).
    std::unique_ptr<agent::AgentDispatcher> EditCommands;
    std::unique_ptr<ContentBrowserPanel> ContentBrowser;
    PerformancePanel Performance;

    [[nodiscard]] std::string_view GetActiveGameName() const noexcept {
        const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->GetGameModule() : nullptr;
        return (Module != nullptr) ? Module->GetName() : std::string_view{};
    }

    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const {
        if (RuntimePtr == nullptr) {
            return {};
        }
        const core::Result<std::string> Text = RuntimePtr->GetVfs().ReadText(ScenePath);
        if (!Text) {
            return {};
        }
        const core::Json Root = core::Json::Parse(*Text).value_or(core::Json());
        if (Root.IsObject() && Root.Contains("required_game_module") && Root["required_game_module"].IsString()) {
            return *Root["required_game_module"].AsString();
        }
        return {};
    }

    [[nodiscard]] std::filesystem::path ResolveProjectRegistryPath() const {
        if (!Config.ProjectRegistryPath.empty()) {
            return {Config.ProjectRegistryPath};
        }
        return platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "projects.json";
    }

    [[nodiscard]] core::Result<core::Json> ReadProjectRegistry() const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        std::ifstream Stream(RegistryPath, std::ios::binary);
        if (!Stream.is_open()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("project registry '{}' not found", RegistryPath.string())
            );
        }
        const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
        std::string ParseError;
        std::optional<core::Json> Parsed = core::Json::Parse(Text, &ParseError);
        if (!Parsed.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(ParseError));
        }
        return *std::move(Parsed);
    }

    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const {
        return ListRegisteredGameScenes(ReadProjectRegistry().value_or(core::Json()), GetActiveGameName());
    }

    [[nodiscard]] core::Result<std::filesystem::path> FindHandoffExecutable(std::string_view GameModule) const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        core::Result<core::Json> Registry = ReadProjectRegistry();
        if (!Registry) {
            return core::Fail(std::move(Registry).error());
        }
        const std::string Executable = FindProjectExecutable(*Registry, GameModule);
        if (Executable.empty()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("no registered game project provides game module '{}'", GameModule)
            );
        }
        std::filesystem::path ExePath = RegistryPath.parent_path() / Executable;
        if (!std::filesystem::exists(ExePath)) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not built yet", ExePath.string()));
        }
        return ExePath;
    }

    core::Result<void> RequestSceneHandoff(std::string_view ScenePath) {
        return RequestSceneHandoff(ScenePath, ReadSceneRequiredModule(ScenePath));
    }

    core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view Module) {
        if (RuntimePtr == nullptr) {
            return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
        }
        if (Module.empty() || Module == GetActiveGameName()) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' runs in this executable; no handoff needed", ScenePath)
            );
        }
        core::Result<std::filesystem::path> Found = FindHandoffExecutable(Module);
        if (!Found) {
            StatusBanner = std::format("Cannot reopen '{}': {}", ScenePath, Found.error().Message);
            return core::Fail(std::move(Found).error());
        }
        const std::filesystem::path& ExePath = *Found;
        PendingHandoff = platform::ProcessLaunchRequest{
            .ExecutablePath = ExePath.string(),
            .Arguments = BuildSceneHandoffArguments(RuntimePtr->GetConfig(), ScenePath),
        };
        PLANA_LOG_INFO(
            "Scene '{}' needs game module '{}': reopening Editor in '{}'",
            ScenePath,
            Module,
            ExePath.filename().string()
        );
        StatusBanner = std::format("Reopening in {}...", ExePath.filename().string());
        RuntimePtr->GetPlatform().RequestQuit();
        return {};
    }

    void PickSceneFromMenu(const std::string& ScenePath) {
        std::string Module = ReadSceneRequiredModule(ScenePath);
        if (!Module.empty() && Module != GetActiveGameName()) {
            HandoffCandidateScene = ScenePath;
            HandoffCandidateModule = std::move(Module);
            OpenDialog(EditorDialog::Handoff);
            return;
        }
        (void)LoadSceneAndResetSelection(ScenePath);
    }

    void StopPlay() {
        ViewportFocused = false;
        if (CurrentPlayState() == EditorPlayState::Editing) {
            return;
        }
        if (!RuntimePtr->GetSceneEdits().IsEmpty()) {
            OpenDialog(EditorDialog::Stop);
            return;
        }
        ReopenSceneStopped();
    }

    void ReopenSceneStopped() {
        const std::string Path = RuntimePtr->GetLoadedScenePath();
        if (!Path.empty()) {
            (void)LoadSceneAndResetSelection(Path);
        }
        RuntimePtr->SetSimulationPaused(true);
        PlayedSinceOpen = false;
        if (Path.empty()) {
            StatusBanner = "Stopped (this scene has no file to reopen)";
        }
    }

    void SetScenePathText(std::string_view PathText) noexcept {
        ScenePathBuffer.fill('\0');
        const usize CopyLength = std::min(PathText.size(), ScenePathBuffer.size() - 1u);
        if (CopyLength > 0) {
            std::memcpy(ScenePathBuffer.data(), PathText.data(), CopyLength);
        }
    }

    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const {
        if (RuntimePtr == nullptr) {
            return {};
        }
        const platform::VirtualFileSystem& Vfs = RuntimePtr->GetVfs();
        std::vector<std::string> Scenes;
        for (const std::string_view Directory :
             {"engine://scenes", "game://scenes", "engine://local/scenes", "game://local/scenes"}) {
            for (std::string& ScenePath : Vfs.ListFiles(Directory, ".scene.json", true)) {
                Scenes.push_back(std::move(ScenePath));
            }
        }
        return Scenes;
    }

    core::Result<void> LoadSceneAndResetSelection(std::string_view Path) {
        if (RuntimePtr == nullptr) {
            return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
        }
        const std::string PathCopy(Path);
        if (PathCopy.empty()) {
            StatusBanner = "Load failed: Scene path is empty";
            return core::Fail(core::ErrorCode::InvalidData, "Scene path is empty");
        }
        if (core::Result<void> Loaded = RuntimePtr->LoadScene(PathCopy); !Loaded) {
            StatusBanner = std::format("Load failed: {}", Loaded.error().Message);
            return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
        }
        PauseIfEditorStart();
        SetScenePathText(PathCopy);
        SelectedEntity = {};
        InitialSelectionDone = false;
        StatusBanner = std::format("Loaded '{}'", PathCopy);
        if (RuntimePtr->IsSceneGameModuleMismatched()) {
            StatusBanner = std::format(
                "Loaded '{}' without its game module '{}': open it from that game's executable (run_plana menu [1])",
                PathCopy,
                RuntimePtr->GetWorld().GetRequiredGameModule()
            );
        }
        return {};
    }

    // Sends the fields the person changed in the Inspector through entity_patch, the edit command agents use, so
    // the edit is checked, saved and followed by physics the same way (AGENTS.md rule `shared-editor-commands`).
    void EditSelectedComponent(const std::string& ComponentName, core::Json Changed) {
        core::Json Params{{"uuid", RuntimePtr->GetWorld().GetUuid(SelectedEntity).ToString()}};
        if (ComponentName == world::NameComponent::DescribeType().Name) {
            Params["set_name"] = std::move(Changed["name"]);
        } else {
            Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
        }
        if (core::Result<core::Json> Patched = EditCommands->InvokeMethod("entity_patch", Params); !Patched) {
            StatusBanner = std::format("{}: {}", ComponentName, Patched.error().Message);
        }
    }

    [[nodiscard]] core::Result<void> SaveSceneOrEdits(bool& OutSceneWritten, std::string& OutPrefabText) {
        OutSceneWritten = false;
        const std::string Path(ScenePathBuffer.data());
        const bool SameFile =
            !Path.empty() && Path == RuntimePtr->GetLoadedScenePath() && RuntimePtr->GetVfs().Exists(Path);
        if (SameFile && RuntimePtr->GetSceneEdits().IsEmpty()) {
            return {};
        }
        std::vector<world::PrefabPatchBack> Prefabs;
        if (core::Result<void> Saved = RuntimePtr->SaveScene(Path, nullptr, &Prefabs); !Saved) {
            return Saved;
        }
        for (const world::PrefabPatchBack& Patch : Prefabs) {
            OutPrefabText += std::format(
                " + prefab '{}' ({} live instance{})",
                Patch.Prefab.GetPath(),
                Patch.InstanceCount,
                Patch.InstanceCount == 1u ? "" : "s"
            );
        }
        OutSceneWritten = true;
        return {};
    }

    static constexpr std::array<f64, 8> PlaySpeedSteps = {0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};

    void ChangePlaySpeed(bool Faster) {
        const f64 Current = RuntimePtr->GetPlaySpeed();
        f64 Next = Current;
        if (Faster) {
            const auto Found = std::ranges::find_if(PlaySpeedSteps, [Current](f64 Step) {
                return Step > Current + 1.0e-6;
            });
            Next = (Found != PlaySpeedSteps.end()) ? *Found : PlaySpeedSteps.back();
        } else {
            const auto Found =
                std::ranges::find_if(PlaySpeedSteps.rbegin(), PlaySpeedSteps.rend(), [Current](f64 Step) {
                    return Step < Current - 1.0e-6;
                });
            Next = (Found != PlaySpeedSteps.rend()) ? *Found : PlaySpeedSteps.front();
        }
        RuntimePtr->SetPlaySpeed(Next);
    }

    void PauseIfEditorStart() {
        if (Config.StartPaused) {
            RuntimePtr->SetSimulationPaused(true);
            PlayedSinceOpen = false;
        }
    }

    [[nodiscard]] EditorPlayState CurrentPlayState() const {
        if (!RuntimePtr->IsSimulationPaused()) {
            return EditorPlayState::Playing;
        }
        return PlayedSinceOpen ? EditorPlayState::Paused : EditorPlayState::Editing;
    }

    void StepOneTick() {
        if (!RuntimePtr->IsSimulationPaused()) {
            RuntimePtr->SetSimulationPaused(true);
            return;
        }
        RuntimePtr->RequestSimulationStep(1);
        PlayedSinceOpen = true;
    }

    bool SaveSceneAndModifiedTuning() {
        if (RuntimePtr == nullptr) {
            return false;
        }
        bool SceneWritten = false;
        std::string PrefabText;
        if (const core::Result<void> Saved = SaveSceneOrEdits(SceneWritten, PrefabText); !Saved) {
            StatusBanner = std::format("Save failed: {}", Saved.error().Message);
            return false;
        }

        std::string TuningWarning;
        u32 SavedTuningCount = 0;
        for (const world::TuningSlot& Slot : RuntimePtr->GetWorld().GetTunings()) {
            const std::string Name(Slot.Name);
            if (!DirtyTuningDomains.contains(Name)) {
                continue;
            }
            core::Result<void> Saved = world::SaveTuningFile(
                RuntimePtr->GetWorld(),
                Slot.Name,
                RuntimePtr->GetVfs(),
                world::TuningConfigPath(Slot)
            );
            if (Saved) {
                DirtyTuningDomains.erase(Name);
                ++SavedTuningCount;
            } else if (TuningWarning.empty()) {
                TuningWarning = std::format("{} ({})", Name, Saved.error().Message);
            }
        }

        ++SavedOperationsCount;
        const std::string SceneText = SceneWritten ? std::format("Saved '{}'{}", ScenePathBuffer.data(), PrefabText)
                                                   : std::format("Scene '{}' unchanged", ScenePathBuffer.data());
        if (!TuningWarning.empty()) {
            StatusBanner = std::format("{} (tuning warning: {})", SceneText, TuningWarning);
        } else if (SavedTuningCount > 0) {
            StatusBanner = std::format("{} + {} tuning file(s)", SceneText, SavedTuningCount);
        } else {
            StatusBanner = SceneText;
        }
        return true;
    }

    void RunCommand(ShortcutCommand Command) {
        switch (Command) {
            case ShortcutCommand::ShowShortcuts:
                ShowShortcuts = !ShowShortcuts;
                return;
            case ShortcutCommand::SaveScene:
                (void)SaveSceneAndModifiedTuning();
                return;
            case ShortcutCommand::TogglePause:
                RuntimePtr->SetSimulationPaused(!RuntimePtr->IsSimulationPaused());
                PlayedSinceOpen = true;
                return;
            case ShortcutCommand::StopPlay:
                StopPlay();
                return;
            case ShortcutCommand::ReloadAll:
                RuntimePtr->RequestFullReload();
                StatusBanner = "Reloading every watched file";
                return;
            case ShortcutCommand::StepOneTick:
                StepOneTick();
                return;
            case ShortcutCommand::CycleVisualization:
                CycleVisualizationMode(*RuntimePtr);
                return;
            case ShortcutCommand::ToggleDebugDraw:
                ToggleDebugDrawing(*RuntimePtr, HiddenDebugDraw);
                return;
            case ShortcutCommand::FocusSelection:
                FocusSelection();
                return;
            case ShortcutCommand::StepBackOneTick:
            case ShortcutCommand::RenameSelected:
            case ShortcutCommand::Undo:
            case ShortcutCommand::Redo:
            case ShortcutCommand::DuplicateSelected:
            case ShortcutCommand::DeleteSelected:
                return;
            case ShortcutCommand::PlaySlower:
                ChangePlaySpeed(false);
                return;
            case ShortcutCommand::PlayFaster:
                ChangePlaySpeed(true);
                return;
            case ShortcutCommand::NewAiChat:
                if (ChatPanel != nullptr) {
                    SetImmersive(false);
                    Shell.SelectPage("page_ai_chat");
                    ViewportFocused = false;
                    ChatPanel->StartNewChatAndFocus();
                }
                return;
            case ShortcutCommand::ReleaseViewportFocus:
                ViewportFocused = false;
                return;
            case ShortcutCommand::ToggleImmersive:
                SetImmersive(!Immersive);
                return;
        }
    }

    void FocusSelection() {
        // While playing, F belongs to the game (and the game camera draws the view).
        if (!RuntimePtr->GetViewerCameraInfo().Enabled) {
            return;
        }
        if (!RuntimePtr->GetWorld().IsAlive(SelectedEntity)) {
            StatusBanner = "Focus: select an entity in Scene Hierarchy first";
            return;
        }
        const std::optional<EntityBounds> Bounds = MeasureEntityBounds(*RuntimePtr, SelectedEntity);
        if (!Bounds.has_value()) {
            StatusBanner = "Focus: the selected entity has no position";
            return;
        }
        RuntimePtr->FocusViewerCamera(Bounds->Center, Bounds->RadiusM);
    }

    void SetImmersive(bool On) {
        if (On == Immersive) {
            return;
        }
        platform::Platform& Window = RuntimePtr->GetPlatform();
        if (On) {
            WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
            (void)Window.SetWindowFullScreen(true);
        } else {
            (void)Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
        }
        Immersive = On;
    }

    struct ShellPage {
        const char* Label;
        const char* Page;
    };
    static constexpr std::array<ShellPage, 8> ShellPages = {{
        {.Label = "editor.panel.viewport", .Page = "page_viewport"},
        {.Label = "editor.panel.hierarchy", .Page = "page_hierarchy"},
        {.Label = "editor.panel.inspector", .Page = "page_inspector"},
        {.Label = "editor.panel.tuning", .Page = "page_tuning"},
        {.Label = "editor.panel.diagnostics", .Page = "page_diagnostics"},
        {.Label = "editor.panel.performance", .Page = "page_performance"},
        {.Label = "editor.panel.content_browser", .Page = "page_content_browser"},
        {.Label = "editor.panel.ai_chat", .Page = "page_ai_chat"},
    }};

    [[nodiscard]] ShellMenuRow CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart = false) {
        return ShellMenuRow{
            .Item = EditorMenuItem{.Label = Label, .Keys = ShortcutLabel(Command), .GroupStart = GroupStart},
            .Run = [this, Command] {
                RunCommand(Command);
            },
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListSceneRows() {
        return {
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.new_scene"},
                .Run =
                    [this] {
                        RuntimePtr->ClearWorldScene("empty");
                        PauseIfEditorStart();
                        SetScenePathText("engine://scenes/untitled.scene.json");
                        StatusBanner = "Created new empty scene";
                        SelectedEntity = {};
                        InitialSelectionDone = false;
                    },
            },
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.load_from_path"},
                .Run =
                    [this] {
                        OpenDialog(EditorDialog::LoadPath);
                    },
            },
            CommandRow("editor.item.save_scene", ShortcutCommand::SaveScene, true),
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.save_scene_as"},
                .Run =
                    [this] {
                        OpenDialog(EditorDialog::SavePath);
                    },
            },
            CommandRow("editor.item.reload_all", ShortcutCommand::ReloadAll, true),
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListLoadSceneRows() {
        std::vector<ShellMenuRow> Rows;
        const std::string_view CurrentPath(ScenePathBuffer.data());
        bool LocalStarted = false;
        for (const std::string& ScenePath : LoadableScenes) {
            const bool Local = IsLocalScenePath(ScenePath);
            Rows.push_back(
                ShellMenuRow{
                    .Item =
                        EditorMenuItem{
                            .Label = "editor.text",
                            .Text = ScenePath,
                            .Checked = ScenePath == CurrentPath,
                            .GroupStart = Local && !LocalStarted,
                        },
                    .Run = [this, ScenePath] {
                        PickSceneFromMenu(ScenePath);
                    },
                }
            );
            LocalStarted = LocalStarted || Local;
        }
        if (Rows.empty()) {
            Rows.push_back(ShellMenuRow{.Item = EditorMenuItem{.Label = "editor.item.no_scenes"}, .Run = [] {}});
        }
        std::string_view ShownProject;
        for (const GameProjectScene& Other : OtherProjectScenes) {
            Rows.push_back(
                ShellMenuRow{
                    .Item =
                        EditorMenuItem{
                            .Label = "editor.text",
                            .Text = std::format("{}: {}", Other.Project, Other.ScenePath),
                            .GroupStart = Other.Project != ShownProject,
                        },
                    .Run = [this, Other] {
                        HandoffCandidateScene = Other.ScenePath;
                        HandoffCandidateModule = Other.Project;
                        OpenDialog(EditorDialog::Handoff);
                    },
                }
            );
            ShownProject = Other.Project;
        }
        return Rows;
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListSimulationRows() {
        return {
            CommandRow(
                RuntimePtr->IsSimulationPaused() ? "editor.item.play" : "editor.item.pause",
                ShortcutCommand::TogglePause
            ),
            CommandRow("editor.item.stop", ShortcutCommand::StopPlay),
            CommandRow("editor.item.step", ShortcutCommand::StepOneTick),
            CommandRow("editor.item.slower", ShortcutCommand::PlaySlower, true),
            CommandRow("editor.item.faster", ShortcutCommand::PlayFaster),
            ShellMenuRow{
                .Item =
                    EditorMenuItem{.Label = "editor.item.normal_speed", .Checked = RuntimePtr->GetPlaySpeed() == 1.0},
                .Run = [this] {
                    RuntimePtr->SetPlaySpeed(1.0);
                },
            },
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListPanelsRows() {
        std::vector<ShellMenuRow> Rows;
        Rows.reserve(ShellPages.size() + 2u);
        for (const ShellPage& Page : ShellPages) {
            Rows.push_back(
                ShellMenuRow{
                    .Item = EditorMenuItem{.Label = Page.Label},
                    .Run = [this, Page] {
                        Shell.SelectPage(Page.Page);
                    },
                }
            );
        }
        Rows.push_back(CommandRow("editor.item.new_ai_chat", ShortcutCommand::NewAiChat, true));
        Rows.push_back(CommandRow("editor.item.immersive", ShortcutCommand::ToggleImmersive));
        return Rows;
    }

    void UpdateMenus(EditorShellResource& State) {
        ShellMenus[static_cast<usize>(ShellMenu::Scene)] = ListSceneRows();
        ShellMenus[static_cast<usize>(ShellMenu::LoadScene)] = ListLoadSceneRows();
        ShellMenus[static_cast<usize>(ShellMenu::Simulation)] = ListSimulationRows();
        ShellMenus[static_cast<usize>(ShellMenu::Visualization)] = ListVisualizationRows(*RuntimePtr);
        ShellMenus[static_cast<usize>(ShellMenu::Show)] = ListShowRows(*RuntimePtr);
        ShellMenus[static_cast<usize>(ShellMenu::Panels)] = ListPanelsRows();
        ShellMenus[static_cast<usize>(ShellMenu::Help)] = {
            CommandRow("editor.item.shortcuts", ShortcutCommand::ShowShortcuts)
        };

        const auto Items = [this](ShellMenu Menu) {
            std::vector<EditorMenuItem> Out;
            for (const ShellMenuRow& Row : ShellMenus[static_cast<usize>(Menu)]) {
                Out.push_back(Row.Item);
            }
            return Out;
        };
        State.SceneMenu = Items(ShellMenu::Scene);
        State.LoadSceneMenu = Items(ShellMenu::LoadScene);
        State.SimulationMenu = Items(ShellMenu::Simulation);
        State.VisualizationMenu = Items(ShellMenu::Visualization);
        State.ShowMenu = Items(ShellMenu::Show);
        State.PanelsMenu = Items(ShellMenu::Panels);
        State.HelpMenu = Items(ShellMenu::Help);
    }

    void UpdateShellState() {
        EditorShellResource& State = Shell.GetResource();
        // Build the rows before the first click, then refresh their labels and actions only while visible.
        if (BuiltFrames == 0 || WasShellMenuOpen) {
            UpdateMenus(State);
        }
        UpdateHierarchyRows();
        UpdateInspectorRows();
        UpdateTuningRows();
        // Runtime keeps the frame history independently of the graph's lifetime.
        const core::StringId Tool = Shell.GetSelectedTab("tools");
        if (Tool == "diagnostics"_id) {
            UpdateDiagnosticsRows();
        } else {
            State.DiagnosticsRows.clear();
        }
        if (Tool == "performance"_id) {
            Performance.Update(*RuntimePtr, State);
        } else {
            State.FrameBars.clear();
            State.PerformanceRows.clear();
        }
        UpdateViewportHint();
        if (ContentBrowser != nullptr) {
            ContentBrowser->Update(Tool == "content_browser"_id, Shell);
        }
        if (ChatPanel != nullptr) {
            ChatPanel->Update(Shell.FindNode("page_ai_chat").has_value(), MakeChatContext(), Shell);
        }
        UpdateDialog();
        UpdateShortcutRows();

        const EditorPlayState Play = CurrentPlayState();
        const bool Running = Play == EditorPlayState::Playing;
        State.PlayIcon = Running ? "editor.icon.pause" : "editor.icon.play";
        State.PlayTip = Running ? "editor.tip.pause" : "editor.tip.play";
        State.PlayKeys = ShortcutLabel(ShortcutCommand::TogglePause);
        State.StopKeys = ShortcutLabel(ShortcutCommand::StopPlay);
        State.StepKeys = ShortcutLabel(ShortcutCommand::StepOneTick);
        switch (Play) {
            case EditorPlayState::Editing:
                State.PlayState = "editor.state.editing";
                State.PlayStateStyle = "editor_muted";
                break;
            case EditorPlayState::Playing:
                State.PlayState = "editor.state.playing";
                State.PlayStateStyle = "editor_playing";
                break;
            case EditorPlayState::Paused:
                State.PlayState = "editor.state.paused";
                State.PlayStateStyle = "editor_paused";
                break;
        }
        State.Status = std::format("{}  |  Tick {}", StatusBanner, RuntimePtr->GetStats().SimTicksExecuted);
        if (const char* ModeBadge = GetVisualizationModeBadge(*RuntimePtr); ModeBadge[0] != '\0') {
            State.Status += std::format("  |  View: {}", ModeBadge);
        }
        if (RuntimePtr->GetPlaySpeed() != 1.0) {
            State.Status += std::format(
                "  |  Speed {:.2g}x ({}/{})",
                RuntimePtr->GetPlaySpeed(),
                ShortcutLabel(ShortcutCommand::PlaySlower),
                ShortcutLabel(ShortcutCommand::PlayFaster)
            );
        }
        if (RuntimePtr->IsSceneGameModuleMismatched()) {
            State.Status += std::format(
                "  |  Scene needs game module '{}' (interactions inactive in this executable)",
                RuntimePtr->GetWorld().GetRequiredGameModule()
            );
        }
    }

    void RunShellAction(const ui::UiRequestedAction& Action) {
        static constexpr std::array<std::pair<core::StringId, ShellMenu>, 7> MenuActions = {{
            {"editor.scene_menu"_id, ShellMenu::Scene},
            {"editor.load_scene"_id, ShellMenu::LoadScene},
            {"editor.simulation_menu"_id, ShellMenu::Simulation},
            {"editor.visualization"_id, ShellMenu::Visualization},
            {"editor.show"_id, ShellMenu::Show},
            {"editor.panels_menu"_id, ShellMenu::Panels},
            {"editor.help_menu"_id, ShellMenu::Help},
        }};
        if (Action.Action == "editor.deselect"_id) {
            SelectedEntity = {};
            InitialSelectionDone = true;
        } else if (
            Action.Action == "editor.select_entity"_id && Action.Item.has_value() &&
            *Action.Item < HierarchySources.size()
        ) {
            const world::EntityId Picked = HierarchySources[*Action.Item].Entity;
            SelectedEntity = Picked == SelectedEntity ? world::EntityId{} : Picked;
            InitialSelectionDone = true;
        } else if (Action.Item.has_value()) {
            RunFieldRowAction(Action);
            Performance.RunAction(Action);
        }
        if (ChatPanel != nullptr) {
            ChatPanel->RunAction(Action, MakeChatContext(), Shell);
        }
        RunDialogAction(Action);
        if (Action.Action == "editor.shortcuts_close"_id) {
            ShowShortcuts = false;
        }
        if (ContentBrowser != nullptr) {
            ContentBrowser->RunAction(Action);
            if (Action.Action == "editor.drop_prefab"_id) {
                DropPrefabOnViewport(core::PrefabPath(Action.Text));
            }
        }
        if (Action.Action == "editor.play_pause"_id) {
            RunCommand(ShortcutCommand::TogglePause);
        } else if (Action.Action == "editor.stop"_id) {
            RunCommand(ShortcutCommand::StopPlay);
        } else if (Action.Action == "editor.step"_id) {
            RunCommand(ShortcutCommand::StepOneTick);
        }
        for (const auto& [Name, Menu] : MenuActions) {
            const std::vector<ShellMenuRow>& Rows = ShellMenus[static_cast<usize>(Menu)];
            if (Action.Action == Name && Action.Item.has_value() && *Action.Item < Rows.size()) {
                Rows[*Action.Item].Run();
            }
        }
    }

    // Spawns the prefab dropped on the 3D view where the pointer let go of it.
    void DropPrefabOnViewport(const core::PrefabPath& Prefab) {
        const std::optional<core::Vec2> Pointer = Shell.GetPointer();
        if (!Pointer.has_value() || !ViewportRect.has_value() || ViewportRect->SizePixels.x <= 0.0f ||
            ViewportRect->SizePixels.y <= 0.0f) {
            return;
        }
        const core::Vec2 Uv = (*Pointer - ViewportRect->MinPixels) / ViewportRect->SizePixels;
        ContentBrowser->SpawnAtViewportPoint(Prefab, (Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f));
    }

    void OpenDialog(EditorDialog Kind) {
        Dialog = Kind;
        if (Kind == EditorDialog::LoadPath || Kind == EditorDialog::SavePath) {
            DialogPath = Kind == EditorDialog::SavePath ? std::string(ScenePathBuffer.data()) : std::string();
            Shell.EditText("dialog_field", DialogPath);
        }
    }

    void UpdateDialog() {
        EditorShellResource& State = Shell.GetResource();
        State.DialogShown = Dialog != EditorDialog::None;
        State.DialogLines.clear();
        State.DialogShowField = false;
        State.DialogShowConfirm = true;
        State.DialogConfirmDisabled = false;
        const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
            State.DialogLines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
        };
        switch (Dialog) {
            case EditorDialog::None:
                break;
            case EditorDialog::Stop:
                State.DialogTitle = "Stop and reopen the scene";
                Line(std::format("Stop reopens '{}' from its file.", RuntimePtr->GetLoadedScenePath()));
                Line(
                    std::format(
                        "Unsaved scene edits are lost (Cancel, then {} to keep them).",
                        ShortcutLabel(ShortcutCommand::SaveScene)
                    ),
                    "editor_question"
                );
                State.DialogConfirm = "Stop";
                break;
            case EditorDialog::Handoff: {
                State.DialogTitle = "Open scene in its game";
                Line(std::format("'{}'", HandoffCandidateScene));
                Line(
                    std::format(
                        "needs game module '{}', which this executable does not provide.",
                        HandoffCandidateModule
                    )
                );
                const core::Result<std::filesystem::path> ExePath = FindHandoffExecutable(HandoffCandidateModule);
                State.DialogShowConfirm = ExePath.has_value();
                if (!ExePath) {
                    Line(std::format("Cannot reopen: {}", ExePath.error().Message), "editor_error");
                    break;
                }
                Line(std::format("Editor will close and reopen in {} on this scene.", ExePath->filename().string()));
                if (!DirtyTuningDomains.empty()) {
                    Line(
                        std::format(
                            "{} tuning domain(s) have unsaved changes (Cancel, then {} to keep them).",
                            DirtyTuningDomains.size(),
                            ShortcutLabel(ShortcutCommand::SaveScene)
                        ),
                        "editor_question"
                    );
                }
                Line("Unsaved scene edits are not carried over.", "editor_muted");
                State.DialogConfirm = "OK";
                break;
            }
            case EditorDialog::LoadPath:
            case EditorDialog::SavePath: {
                const bool Saving = Dialog == EditorDialog::SavePath;
                State.DialogTitle = "Scene path";
                Line(Saving ? "Save the scene to:" : "Load the scene at:");
                State.DialogShowField = true;
                State.DialogConfirm = Saving ? "Save" : "Load";
                State.DialogConfirmDisabled = DialogPath.empty();
                break;
            }
        }
    }

    void ConfirmDialog() {
        const EditorDialog Confirmed = std::exchange(Dialog, EditorDialog::None);
        switch (Confirmed) {
            case EditorDialog::None:
                break;
            case EditorDialog::Stop:
                ReopenSceneStopped();
                break;
            case EditorDialog::Handoff:
                (void)RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule);
                break;
            case EditorDialog::SavePath:
                if (!DialogPath.empty()) {
                    SetScenePathText(DialogPath);
                    (void)SaveSceneAndModifiedTuning();
                }
                break;
            case EditorDialog::LoadPath:
                if (!DialogPath.empty()) {
                    PickSceneFromMenu(DialogPath);
                }
                break;
        }
    }

    void RunDialogAction(const ui::UiRequestedAction& Action) {
        if (Dialog == EditorDialog::None) {
            return;
        }
        if (Action.Action == "editor.dialog_cancel"_id) {
            Dialog = EditorDialog::None;
        } else if (Action.Action == "editor.dialog_field"_id) {
            DialogPath = Action.Text;
            // Enter in the field confirms; leaving it (Input 2) or typing (Input 0) does not.
            if (Action.Input == 1.0f) {
                ConfirmDialog();
            }
        } else if (Action.Action == "editor.dialog_confirm"_id) {
            const bool NeedsPath = Dialog == EditorDialog::LoadPath || Dialog == EditorDialog::SavePath;
            const bool CanConfirm = Dialog == EditorDialog::Handoff
                ? FindHandoffExecutable(HandoffCandidateModule).has_value()
                : !(NeedsPath && DialogPath.empty());
            if (CanConfirm) {
                ConfirmDialog();
            }
        }
    }

    void UpdateShortcutRows() {
        EditorShellResource& State = Shell.GetResource();
        State.ShortcutsShown = ShowShortcuts;
        State.ShortcutRows.clear();
        if (!ShowShortcuts) {
            return;
        }
        std::string_view Group;
        for (const ShortcutInfo& Row :
             CollectShortcuts(RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>())) {
            if (Row.Group != Group) {
                Group = Row.Group;
                State.ShortcutRows.push_back(EditorReportItem{.Label = Row.Group, .Style = "editor_heading"});
            }
            State.ShortcutRows.push_back(
                EditorReportItem{.Template = std::string(KeysRow), .Label = Row.Keys, .Value = Row.Action}
            );
        }
    }

    // Sizes the 3D view to the shell's viewport node as just laid out (the whole window while immersive) and hands the
    // shell its texture.
    void PlaceViewport() {
        const std::optional<ui::UiNodeRect> Image = Shell.FindNode(Immersive ? "immersive_image" : "viewport_image");
        render::Renderer* const TargetRenderer = RuntimePtr->GetRenderer();
        if (!Image.has_value() || TargetRenderer == nullptr) {
            ViewportRect.reset();
            ViewportFocused = false;
        } else {
            ViewportRect = Image;
            const u32 Width = static_cast<u32>(std::max(64.0f, Image->SizePixels.x));
            const u32 Height = static_cast<u32>(std::max(64.0f, Image->SizePixels.y));
            TargetRenderer->SetViewportSize(Width, Height);
            Shell.SetTexture(
                "viewport"_id,
                ui::UiImageInfo{
                    .BindlessTextureIndex = TargetRenderer->GetViewportBindlessTextureIndex(),
                    .SizePixels = Image->SizePixels,
                }
            );
        }
    }

    // The hint and frame over the 3D view: who has the input, and the play state.
    void UpdateViewportHint() {
        EditorShellResource& State = Shell.GetResource();
        const EditorPlayState Play = CurrentPlayState();
        if (Play == EditorPlayState::Playing) {
            State.ViewportHint = ViewportFocused ? "editor.viewport.game_focused" : "editor.viewport.game";
        } else {
            State.ViewportHint = ViewportFocused ? "editor.viewport.viewer_focused" : "editor.viewport.viewer";
        }
        State.ViewportHintStyle = ViewportFocused ? "editor_body" : "editor_muted";
        switch (Play) {
            case EditorPlayState::Playing:
                State.ViewportFrame = "editor_view_playing";
                break;
            case EditorPlayState::Paused:
                State.ViewportFrame = "editor_view_paused";
                break;
            case EditorPlayState::Editing:
                State.ViewportFrame = ViewportFocused ? "editor_view_focused" : "editor_view_editing";
                break;
        }
        State.HelpKeys = ShortcutLabel(ShortcutCommand::ShowShortcuts);
        State.ReleaseKeys = ShortcutLabel(ShortcutCommand::ReleaseViewportFocus);
        State.ImmersiveKeys = ShortcutLabel(ShortcutCommand::ToggleImmersive);
    }

    // True when the pointer is on the 3D view and no shell menu covers it.
    [[nodiscard]] bool IsPointerOnViewport(bool MenuOpen) const {
        if (Immersive) {
            return true;
        }
        const std::optional<core::Vec2> Pointer = Shell.GetPointer();
        if (MenuOpen || !Pointer.has_value() || !ViewportRect.has_value()) {
            return false;
        }
        const core::Vec2 Local = *Pointer - ViewportRect->MinPixels;
        return Local.x >= 0.0f && Local.y >= 0.0f && Local.x < ViewportRect->SizePixels.x &&
            Local.y < ViewportRect->SizePixels.y;
    }

    void UpdateHierarchyRows() {
        world::World& WorldRef = RuntimePtr->GetWorld();
        const auto Entities = WorldRef.GetAliveEntitiesSorted();
        if (!InitialSelectionDone && !WorldRef.IsAlive(SelectedEntity) && !Entities.empty()) {
            SelectedEntity = Entities.front();
            InitialSelectionDone = true;
        }
        auto& Rows = Shell.GetResource().Entities;
        Rows.resize(Entities.size());
        HierarchySources.resize(Entities.size());
        for (usize Index = 0; Index < Entities.size(); ++Index) {
            const world::EntityId Entity = Entities[Index];
            const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Entity);
            const std::string_view Name =
                EntityName != nullptr ? std::string_view(EntityName->Name) : std::string_view{};
            HierarchyRowSource& Source = HierarchySources[Index];
            EditorEntityItem& Row = Rows[Index];
            if (Source.Entity != Entity || Source.Name != Name) {
                Source.Entity = Entity;
                Source.Name = Name;
                Row.Text =
                    Name.empty() ? std::format("Entity #{}", Entity.Index) : std::format("{} [{}]", Name, Entity.Index);
            }
            Row.Style = Entity == SelectedEntity ? "editor_selected" : "row";
        }
    }

    void UpdateInspectorRows() {
        EditorShellResource& State = Shell.GetResource();
        InspectorRows = FieldRows{};
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (!WorldRef.IsAlive(SelectedEntity)) {
            State.InspectorTitle = "Select an entity in Scene Hierarchy.";
            State.InspectorNote.clear();
            State.InspectorRows.clear();
            return;
        }
        State.InspectorTitle = std::format(
            "Entity #{} (gen {})  {}",
            SelectedEntity.Index,
            SelectedEntity.Generation,
            WorldRef.GetUuid(SelectedEntity).ToString()
        );
        State.InspectorNote.clear();
        if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, SelectedEntity, Instance)) {
            State.InspectorNote = std::format(
                "Prefab instance of '{}'. Save writes edits made here into the prefab, so all {} live instance{} take "
                "them (the root's placement and name stay in the scene).",
                Instance.Prefab.GetPath(),
                Instance.LiveInstanceCount,
                Instance.LiveInstanceCount == 1u ? "" : "s"
            );
        }
        for (const world::IComponentPool* Pool : WorldRef.GetEntityComponentPools(SelectedEntity)) {
            const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
            const bool Open = !ClosedSections.contains(Component.Name);
            InspectorRows.AddHeader(Component.Name, Open);
            if (Open) {
                // A component another module writes shows its values but takes no edits.
                InspectorRows
                    .AddFields(Component.Name, Component, Pool->GetRaw(SelectedEntity), !Pool->HasWriteOwner());
            }
        }
        if (WorldRef.Has<anim::SkinnedMeshComponent>(SelectedEntity)) {
            AddMotionMatchingRows(WorldRef);
        }
        State.InspectorRows = std::move(InspectorRows.Items);
    }

    void AddMotionMatchingRows(const world::World& WorldRef) {
        const core::Json Inspect = RuntimePtr->GetAnimationEngine().InspectEntity(WorldRef, SelectedEntity);
        const core::Json& Motion = Inspect["motion_matching"];
        if (!Motion["active"].AsBool().value_or(false) || !Motion.Contains("last_search")) {
            return;
        }
        constexpr std::string_view Section = "Motion matching search";
        const bool Open = !ClosedSections.contains(Section);
        InspectorRows.AddHeader(Section, Open);
        if (!Open) {
            return;
        }
        InspectorRows.AddNote(
            "Jumps, database frames",
            std::format(
                "{}, {}",
                Motion["jump_count"].AsU32().value_or(0u),
                Motion["database_frames"].AsU32().value_or(0u)
            )
        );
        const core::Json& Search = Motion["last_search"];
        constexpr std::array<std::pair<const char*, const char*>, 8> Parts{{
            {"foot_position", "Foot position"},
            {"foot_velocity", "Foot velocity"},
            {"hips_velocity", "Hips velocity"},
            {"trajectory_position", "Trajectory position"},
            {"trajectory_direction", "Trajectory direction"},
            {"past_trajectory_position", "Past trajectory position"},
            {"past_trajectory_direction", "Past trajectory direction"},
            {"gait_mismatch", "Gait mismatch"},
        }};
        for (const auto& [Which, Label] : std::array<std::pair<const char*, const char*>, 2>{
                 {{"current", "Playing clip"}, {"best", "Best other frame"}}
             }) {
            if (!Search.Contains(Which) || !Search[Which].IsObject()) {
                InspectorRows.AddNote(Label, "none");
                continue;
            }
            const core::Json& Costs = Search[Which];
            InspectorRows.AddNote(Label, std::format("{:.3f}", Costs["total"].AsF32().value_or(0.0f)));
            for (const auto& [Key, PartLabel] : Parts) {
                InspectorRows.AddNote(
                    std::format("  {}", PartLabel),
                    std::format("{:.3f}", Costs[Key].AsF32().value_or(0.0f))
                );
            }
        }
    }

    void UpdateTuningRows() {
        const world::World& World = RuntimePtr->GetWorld();
        const auto Sections = World.GetTunings() | std::views::transform([this](const world::TuningSlot& Slot) {
                                  return TuningSection{
                                      .Type = Slot.Descriptor,
                                      .Revision = Slot.Revision,
                                      .Open = !ClosedSections.contains(Slot.Name)
                                  };
                              });
        if (std::ranges::equal(ShownTunings, Sections)) {
            return;
        }
        ShownTunings.assign(Sections.begin(), Sections.end());
        TuningRows = FieldRows{};
        for (usize Index = 0; Index < ShownTunings.size(); ++Index) {
            const world::TuningSlot& Slot = World.GetTunings()[Index];
            TuningRows.AddHeader(Slot.Name, ShownTunings[Index].Open);
            if (ShownTunings[Index].Open) {
                TuningRows.AddFields(Slot.Name, *Slot.Descriptor, Slot.Find(World), true);
                TuningRows.AddButton(Slot.Name, std::format("Save {}", world::TuningConfigPath(Slot)));
            }
        }
        Shell.GetResource().TuningRows = std::move(TuningRows.Items);
    }

    void SaveTuning(std::string_view Name) {
        const world::TuningSlot* Slot = RuntimePtr->GetWorld().FindTuning(Name);
        if (Slot == nullptr) {
            return;
        }
        const std::string ConfigPath = world::TuningConfigPath(*Slot);
        if (const core::Result<void> Saved =
                world::SaveTuningFile(RuntimePtr->GetWorld(), Slot->Name, RuntimePtr->GetVfs(), ConfigPath)) {
            DirtyTuningDomains.erase(std::string(Name));
            StatusBanner = std::format("Saved {}", ConfigPath);
        } else {
            StatusBanner = std::format("Save {} failed: {}", ConfigPath, Saved.error().Message);
        }
    }

    // A row of the Inspector or Tuning list asked for its action: open or close a section, save a tuning, or edit a
    // field through the same command an agent uses.
    void RunFieldRowAction(const ui::UiRequestedAction& Action) {
        const bool OnTuning = Action.List == "tuning_rows"_id;
        if (!OnTuning && Action.List != "inspector_rows"_id) {
            return;
        }
        const FieldRowSource* Row = (OnTuning ? TuningRows : InspectorRows).Find(Action);
        if (Row == nullptr) {
            return;
        }
        if (Row->Kind == FieldRowKind::Header) {
            if (ClosedSections.erase(Row->Owner) == 0u) {
                ClosedSections.insert(Row->Owner);
            }
            return;
        }
        if (Row->Kind == FieldRowKind::Button) {
            SaveTuning(Row->Owner);
            return;
        }
        std::optional<core::Json> Value = ReadFieldEdit(*Row, Action);
        if (!Value.has_value() || *Value == Row->Current) {
            return;
        }
        core::Json Changed = core::Json::MakeObject();
        Changed[Row->Field->JsonKey] = std::move(*Value);
        if (!OnTuning) {
            EditSelectedComponent(Row->Owner, std::move(Changed));
        } else if (const core::Result<core::Json> Patched = RuntimePtr->PatchTuning(Row->Owner, Changed)) {
            DirtyTuningDomains.insert(Row->Owner);
        } else {
            StatusBanner = std::format("{}: {}", Row->Owner, Patched.error().Message);
        }
    }

    void UpdateDiagnosticsRows() {
        std::vector<EditorReportItem>& Rows = Shell.GetResource().DiagnosticsRows;
        Rows.clear();
        const auto Line = [&Rows](std::string Text) {
            Rows.push_back(EditorReportItem{.Label = std::move(Text)});
        };
        Line(std::format("Hot-Reloads: {}", RuntimePtr->GetStats().HotReloadEventsApplied));
        const render::Renderer& TargetRenderer = *RuntimePtr->GetRenderer();
        const render::RenderFrameStats& FStats = TargetRenderer.GetLastFrameStats();
        const rhi::Device& Device = TargetRenderer.GetDevice();
        Line(
            std::format(
                "Draws: {} | Instances: {} | Triangles: {} | CSM Cascades: {}",
                FStats.DrawCalls,
                FStats.InstancesSubmitted,
                FStats.TrianglesSubmitted,
                FStats.ShadowCascadesRendered
            )
        );
        Line(
            std::format(
                "RHI Pending Deletions: {} | Free Bindless Texture Slots: {} | Async Jobs: {}",
                Device.GetPendingDeletionCount(),
                Device.GetFreeBindlessTextureSlotCount(),
                RuntimePtr->GetAssetManager().GetPendingAsyncCount()
            )
        );
        const physics::PhysicsWorld& PhysicsRef = RuntimePtr->GetPhysicsWorld();
        Line(
            std::format(
                "Input Context: {} | Jolt Bodies: {} active / {} total | Contacts: {}",
                RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>().ActiveContext.GetText(),
                PhysicsRef.GetActiveBodyCount(),
                PhysicsRef.GetTotalBodyCount(),
                PhysicsRef.GetLastStepContactCount()
            )
        );
        std::as_const(RuntimePtr->GetWorld())
            .Each<physics::CharacterControllerRuntimeComponent>(
                [&](world::EntityId CharacterEntity, const physics::CharacterControllerRuntimeComponent& Character) {
                    Line(
                        std::format(
                            "Character #{} : State={} | HorizontalSpeed={:.2f} m/s | Grounded={}",
                            CharacterEntity.Index,
                            core::EnumName(Character.State),
                            Character.HorizontalSpeedMps,
                            Character.IsGrounded ? "Yes" : "No"
                        )
                    );
                }
            );
    }

    void OnBeforeRender(const runtime::FrameContext& FrameContext) {
        PLANA_PROFILE_SCOPE("EditorSession::OnBeforeRender");
        if (!Initialized || RuntimePtr == nullptr || RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        for (const ui::UiRequestedAction& Action : std::exchange(PendingShellActions, {})) {
            RunShellAction(Action);
        }
        if (const bool MenuOpen = Shell.IsMenuOpen(); MenuOpen != WasShellMenuOpen) {
            if (MenuOpen) {
                LoadableScenes = ListLoadableScenes();
                OtherProjectScenes = ListOtherProjectScenes();
            }
            WasShellMenuOpen = MenuOpen;
        }
        UpdateShellState();

        const platform::InputFrame Keys = std::exchange(FrameKeys, {});
        const bool Typing = IsTyping();
        for (usize Index = 0; Index < EditorShortcuts.size(); ++Index) {
            const EditorShortcut& Shortcut = EditorShortcuts[Index];
            const bool Blocked = Typing || Dialog != EditorDialog::None;
            const bool Allowed = !Shortcut.Planned && (!Blocked || Shortcut.InTextInput);
            const bool Fired = Shortcut.Repeat
                ? ShortcutRepeats[Index].Fires(Keys, Shortcut.Chord, FrameContext.FrameDeltaSec)
                : WasChordPressed(Keys, Shortcut.Chord);
            if (Allowed && Fired) {
                RunCommand(Shortcut.Command);
            }
        }
        const bool Running = !RuntimePtr->IsSimulationPaused();
        if (Running) {
            PlayedSinceOpen = true;
        }
        if (Running && !WasRunning) {
            SelectedEntity = {};
            InitialSelectionDone = true;
        }
        WasRunning = Running;
        if (!Typing) {
            HandleViewHotkeys(*RuntimePtr, Keys);
        }

        world::World& WorldRef = RuntimePtr->GetWorld();
        const u64 SelectedPacked = WorldRef.IsAlive(SelectedEntity) ? SelectedEntity.Pack64() : 0ULL;
        RuntimePtr->GetRenderer()->SetSelectedEntityId(SelectedPacked);

        // Immersive, the shell shows only the 3D view.
        const render::Renderer& Renderer = *RuntimePtr->GetRenderer();
        Shell.GetResource().Immersive = Immersive;
        // The conversation follows new rows while it is scrolled to its end.
        const bool ChatAtEnd = Shell.IsScrolledToEnd("chat_rows");
        Shell.Update(FrameContext.FrameDeltaSec, Renderer.GetTargetWidth(), Renderer.GetTargetHeight());
        if (ChatAtEnd) {
            Shell.ScrollToEnd("chat_rows");
        }
        PlaceViewport();
        RuntimePtr->GetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, Shell.GetDrawList());
        ++BuiltFrames;
    }

    [[nodiscard]] AiChatContextInfo MakeChatContext() const {
        AiChatContextInfo Info;
        Info.GameProject = std::string(GetActiveGameName());
        Info.ScenePath = RuntimePtr->GetLoadedScenePath();
        Info.SimTick = RuntimePtr->GetStats().SimTicksExecuted;
        Info.SimulationPaused = RuntimePtr->IsSimulationPaused();
        Info.PlaySpeed = RuntimePtr->GetPlaySpeed();
        const world::World& WorldRef = RuntimePtr->GetWorld();
        if (WorldRef.IsAlive(SelectedEntity)) {
            Info.SelectedUuid = WorldRef.GetUuid(SelectedEntity).ToString();
            if (const auto* EntityName = WorldRef.TryGet<world::NameComponent>(SelectedEntity); EntityName != nullptr) {
                Info.SelectedName = EntityName->Name;
            }
        }
        return Info;
    }

    void UpdateViewportFocus(const platform::InputFrame& Input, bool MenuWasOpen) {
        if (Input.Injected) {
            return;
        }
        const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft) ||
            Input.WasKeyPressed(platform::KeyCode::MouseRight) || Input.WasKeyPressed(platform::KeyCode::MouseMiddle);
        if (Clicked && IsPointerOnViewport(MenuWasOpen)) {
            ViewportFocused = true;
            return;
        }
        if (Input.WasKeyPressed(platform::KeyCode::Escape)) {
            ViewportFocused = false;
        }
        if (Clicked && !RuntimePtr->GetPlatform().IsMouseLocked()) {
            ViewportFocused = false;
        }
        if (!RuntimePtr->GetPlatform().HasWindowFocus() || IsTyping()) {
            ViewportFocused = false;
        }
    }

    // Keys type into a text field, so they are not shortcuts or game input.
    [[nodiscard]] bool IsTyping() const noexcept {
        return Shell.IsEditingText();
    }

    void OnInputStage(const runtime::FrameContext& Frame) {
        if (!Initialized || RuntimePtr == nullptr) {
            return;
        }
        // Before the runtime takes the frame's input from an Editor that does not give it to the game; the buttons
        // and shortcuts run with the frame's UI (OnBeforeRender).
        const bool MenuWasOpen = Shell.IsMenuOpen();
        if (Dialog != EditorDialog::None) {
            // Escape cancels the dialog and Enter confirms it, unless Enter ends typing in its field (which asks for
            // the field's action itself).
            if (Frame.Input.WasKeyPressed(platform::KeyCode::Escape)) {
                PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_cancel"_id});
            } else if (Frame.Input.WasKeyPressed(platform::KeyCode::Enter) && !Shell.IsEditingText()) {
                PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_confirm"_id});
            }
        }
        if (!Immersive) {
            std::vector<ui::UiRequestedAction> Pressed = Shell.HandleInput(Frame.Input);
            PendingShellActions.insert(PendingShellActions.end(), Pressed.begin(), Pressed.end());
        }
        FrameKeys.KeysDownMask = Frame.Input.KeysDownMask;
        FrameKeys.AddKeyTransitions(Frame.Input);
        UpdateViewportFocus(Frame.Input, MenuWasOpen);
        const bool SaveChordHeld = IsChordHeld(Frame.Input, FindShortcut(ShortcutCommand::SaveScene).Chord);
        const bool SuppressSimInput = !ViewportFocused || IsTyping() || SaveChordHeld;
        RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
        RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
        RuntimePtr->SetViewerCameraEnabled(CurrentPlayState() != EditorPlayState::Playing);
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (!WorldRef.IsAlive(SelectedEntity)) {
            return;
        }
        const bool HasRenderableMesh = WorldRef.TryGet<world::MeshComponent>(SelectedEntity) != nullptr;
        if (!HasRenderableMesh) {
            if (const auto* Transform = WorldRef.TryGet<world::TransformComponent>(SelectedEntity);
                Transform != nullptr) {
                WorldRef.GetDebugDraw().AddWireBox(
                    Transform->Position,
                    core::Vec3{0.35f, 0.35f, 0.35f},
                    Transform->Rotation,
                    core::Vec4{1.0f, 0.58f, 0.10f, 0.95f},
                    false,
                    1
                );
                WorldRef.GetDebugDraw().AddWorldAxes(Transform->Position, 0.65f, false, 1);
            }
        }
    }
};

EditorSession::EditorSession()
    : Impl(std::make_unique<ImplState>()) {}

EditorSession::~EditorSession() {
    Shutdown();
}

bool EditorSession::Initialize(runtime::Runtime& TargetRuntime, const EditorConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    if (!TargetRuntime.IsInitialized() || TargetRuntime.GetRenderer() == nullptr) {
        PLANA_LOG_ERROR("EditorSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    if (const core::Result<void> ShellUp = Impl->Shell.Initialize(TargetRuntime); !ShellUp) {
        PLANA_LOG_ERROR("Editor shell: {}", ShellUp.error().Message);
        Impl->Shell.Shutdown();
        return false;
    }
    Impl->RuntimePtr = &TargetRuntime;
    Impl->ShownTunings.clear();
    Impl->HierarchySources.clear();
    Impl->Config = Config;
    Impl->PlayedSinceOpen = true;
    Impl->PauseIfEditorStart();
    ShowPlayerStarts(TargetRuntime);
    Impl->BuiltFrames = 0;
    Impl->WasShellMenuOpen = false;
    Impl->SavedOperationsCount = 0;
    Impl->FrameKeys = {};
    Impl->ShortcutRepeats = {};
    Impl->ShowShortcuts = false;
    Impl->DirtyTuningDomains.clear();

    Impl->ChatPanel = std::make_unique<AiChatPanel>(
        TargetRuntime,
        Config.AiChatStateDirectory.empty() ? GetDefaultAiChatStateDirectory()
                                            : platform::Utf8ToPath(Config.AiChatStateDirectory),
        Config.ConnectAiChatAtStart
    );
    if (Impl->ChatPanel->IsContinuingGame()) {
        Impl->PlayedSinceOpen = true;
    }
    const std::string& LoadedPath = TargetRuntime.GetLoadedScenePath();
    Impl->SetScenePathText(LoadedPath.empty() ? std::string_view("engine://scenes/untitled.scene.json") : LoadedPath);

    rhi::Device& Device = TargetRuntime.GetRenderer()->GetDevice();
    Impl->UiLinearSampler = Device.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "EditorLinearClampSampler",
        }
    );
    Impl->EditCommands = std::make_unique<agent::AgentDispatcher>(TargetRuntime);
    Impl->ContentBrowser = std::make_unique<ContentBrowserPanel>(
        TargetRuntime,
        *Impl->EditCommands,
        Impl->UiLinearSampler,
        Config.ThumbnailRendererPath
    );

    TargetRuntime.GetRenderer()->SetViewportCompositionMode(true);
    Impl->Immersive = false;
    TargetRuntime.GetPlatform().SetFullScreenKeyEnabled(false);
    Impl->InputCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeTicks,
        [this](const runtime::FrameContext& Frame) {
            Impl->OnInputStage(Frame);
        }
    );
    Impl->BeforeRenderCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeRender,
        [this](const runtime::FrameContext& Context) {
            Impl->OnBeforeRender(Context);
        }
    );

    Impl->Initialized = true;
    PLANA_LOG_INFO("Initialized EditorSession");
    return true;
}

void EditorSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    if (Impl->ChatPanel != nullptr) {
        Impl->ChatPanel->Shutdown();
        Impl->ChatPanel.reset();
    }
    Impl->ContentBrowser.reset();
    Impl->EditCommands.reset();

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->UnregisterFrameHook(Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterFrameHook(Impl->BeforeRenderCallbackId);
        Impl->InputCallbackId = 0;
        Impl->BeforeRenderCallbackId = 0;
        Impl->Shell.Shutdown();
        Impl->SetImmersive(false);
        Impl->RuntimePtr->GetPlatform().SetFullScreenKeyEnabled(true);
        Impl->RuntimePtr->SetFreeCameraEnabled(true);
        Impl->RuntimePtr->SetViewerCameraEnabled(false);
        Impl->RuntimePtr->SetSimulationInputSuppressed(false);
        Impl->RuntimePtr->SetSimulationPaused(false);
        if (Impl->RuntimePtr->GetRenderer() != nullptr && Impl->RuntimePtr->GetRenderer()->IsInitialized()) {
            Impl->RuntimePtr->GetRenderer()->SetSelectedEntityId(0ULL);
            Impl->RuntimePtr->GetRenderer()->SetViewportCompositionMode(false);
            if (Impl->UiLinearSampler.IsValid()) {
                Impl->RuntimePtr->GetRenderer()->GetDevice().DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
        }
    }

    Impl->RuntimePtr = nullptr;
    Impl->Initialized = false;
}

bool EditorSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void EditorSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->SelectedEntity = Entity;
    }
}

world::EntityId EditorSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->SelectedEntity : world::EntityId{};
}

void EditorSession::SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept {
    if (Impl) {
        Impl->SetScenePathText(LogicalOrPhysicalPath);
    }
}

std::string EditorSession::GetScenePath() const {
    return Impl ? std::string(Impl->ScenePathBuffer.data()) : std::string{};
}

std::vector<std::string> EditorSession::ListLoadableScenes() const {
    return Impl ? Impl->ListLoadableScenes() : std::vector<std::string>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath);
}

std::vector<GameProjectScene> EditorSession::ListOtherProjectScenes() const {
    return Impl ? Impl->ListOtherProjectScenes() : std::vector<GameProjectScene>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath, GameModule);
}

std::optional<platform::ProcessLaunchRequest> EditorSession::TakePendingHandoff() {
    if (!Impl) {
        return std::nullopt;
    }
    return std::exchange(Impl->PendingHandoff, std::nullopt);
}

core::Result<void> EditorSession::LoadScene(std::string_view LogicalOrPhysicalPath) {
    if (!Impl || !Impl->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->LoadSceneAndResetSelection(LogicalOrPhysicalPath);
}

EditorPlayState EditorSession::GetPlayState() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return EditorPlayState::Editing;
    }
    return Impl->CurrentPlayState();
}

void EditorSession::FocusViewport() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->ViewportFocused = true;
    }
}

bool EditorSession::IsViewportFocused() const noexcept {
    return Impl && Impl->ViewportFocused;
}

std::optional<ui::UiNodeRect> EditorSession::FindShellNode(std::string_view Name) const {
    return Impl ? Impl->Shell.FindNode(Name) : std::nullopt;
}

bool EditorSession::IsImmersive() const noexcept {
    return Impl && Impl->Immersive;
}

bool EditorSession::IsShortcutsWindowOpen() const noexcept {
    return Impl && Impl->ShowShortcuts;
}

std::vector<ShortcutInfo> EditorSession::ListShortcuts() const {
    if (!Impl || Impl->RuntimePtr == nullptr) {
        return {};
    }
    return CollectShortcuts(Impl->RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>());
}

u64 EditorSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

usize EditorSession::CountShownPrefabThumbnails() const noexcept {
    return (Impl && Impl->ContentBrowser != nullptr) ? Impl->ContentBrowser->CountShownThumbnails() : 0u;
}

void EditorSession::BringContentBrowserToFront() noexcept {
    if (Impl) {
        Impl->Shell.SelectPage("page_content_browser");
    }
}

bool EditorSession::IsContentBrowserShown() const noexcept {
    return Impl && Impl->ContentBrowser != nullptr && Impl->ContentBrowser->IsShowingContents();
}

bool EditorSession::IsAiChatConnected() const noexcept {
    return Impl && Impl->ChatPanel != nullptr && Impl->ChatPanel->IsConnected();
}

std::shared_ptr<agent::RebuildRestartSwitch> EditorSession::GetRebuildRestartSwitch() const {
    return (Impl && Impl->ChatPanel != nullptr) ? Impl->ChatPanel->GetRebuildRestartSwitch() : nullptr;
}

u64 EditorSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

}  // namespace plana::editor
