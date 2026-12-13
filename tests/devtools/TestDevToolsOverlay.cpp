#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

#if !defined(PLANA_HEADLESS_ONLY)

#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/core/Types.h"
#include "plana/devtools/DevToolsApp.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"

namespace {

// tests/CMakeLists.txt passes the built fake agent's path; the fallback only serves tools that parse this file alone.
#if !defined(PLANA_TEST_FAKE_ACP_AGENT_PATH)
#define PLANA_TEST_FAKE_ACP_AGENT_PATH "plana_test_fake_acp_agent"
#endif
#if !defined(PLANA_TEST_CLI_PATH)
#define PLANA_TEST_CLI_PATH "plana"
#endif

}  // namespace

TEST_CASE("plana::devtools Dear ImGui docked workspace composites 3D PBR viewport cleanly", "[devtools]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools composition test");
    }

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Engine.GetRenderer()->IsViewportCompositionMode());

    // Step 3 frames so Docking layout settles, font texture uploads, and 3D PBR viewport renders
    REQUIRE(Engine.StepFrames(3) == 3);
    REQUIRE(Session.GetBuiltFrames() == 3);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    // Select a Mesh entity and verify SelectionMaskPass + SelectionOutlinePass execute
    plana::world::EntityId MeshEntity{};
    Engine.GetWorld().Each<plana::world::MeshComponent>([&](plana::world::EntityId Entity,
                                                            const plana::world::MeshComponent&) {
        if (!MeshEntity.IsValid()) {
            MeshEntity = Entity;
        }
    });
    REQUIRE(MeshEntity.IsValid());
    Session.SelectEntity(MeshEntity);

    plana::render::ImageRgba8 DevToolsCapture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(DevToolsCapture, true));
    REQUIRE(DevToolsCapture.Width == 960);
    REQUIRE(DevToolsCapture.Height == 540);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    const auto GraphJson = Engine.GetRenderer()->GetLastRenderGraph().Inspect();
    bool FoundSelectionOutlinePass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"].Elements()) {
        if (PassEntry.StringOr("name") == "SelectionOutlinePass") {
            FoundSelectionOutlinePass = true;
            break;
        }
    }
    REQUIRE(FoundSelectionOutlinePass);

    // Resizing docked 3D viewport must preserve ViewportBindlessTextureIndex without validation
    // errors
    const plana::u32 InitialViewBindless = Engine.GetRenderer()->GetViewportBindlessTextureIndex();
    Engine.GetRenderer()->SetViewportSize(640, 360);
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Engine.GetRenderer()->GetViewportBindlessTextureIndex() == InitialViewBindless);

    // Pausing simulation via Runtime must not overwrite the play speed
    Engine.SetPlaySpeed(1.25);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(1) == 1);
    REQUIRE(Engine.GetPlaySpeed() == 1.25);
    Engine.SetSimulationPaused(false);
    Engine.SetPlaySpeed(1.0);

    // Verify >65,535 overlay vertices & negative scissor offsets render cleanly without wraparound
    // or Vulkan Validation errors
    Session.Shutdown();
    {
        plana::core::UiDrawList HeavyOverlay{};
        HeavyOverlay.DisplayWidth = 960;
        HeavyOverlay.DisplayHeight = 540;
        constexpr plana::u32 QuadCount = 17000u;  // 68,000 vertices (> 65,535 16-bit limit)
        HeavyOverlay.Vertices.resize(static_cast<plana::usize>(QuadCount) * 4ULL);
        HeavyOverlay.Indices = {0u, 1u, 2u, 0u, 2u, 3u};
        HeavyOverlay.Commands.push_back(
            plana::core::UiDrawCommand{
                .FirstIndex = 0u,
                .IndexCount = 6u,
                .VertexOffset = static_cast<plana::i32>((QuadCount - 1u) * 4u),
                .Scissor = {.X = -20, .Y = -15, .Width = 80u, .Height = 60u},
                .BindlessTextureIndex = plana::core::UiNoTexture,
            }
        );
        Engine.GetRenderer()->SetUiDrawList(plana::render::UiDrawLayer::Tools, std::move(HeavyOverlay));
        REQUIRE(Engine.GetRenderer()->RenderFrame(false));
    }

    const auto Value = Engine.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);

    // Verify Ctrl+S shortcut saves the active scene JSON atomically into VFS content root
    {
        const std::filesystem::path TemporaryDirectory =
            plana::test::MakeUniqueTemporaryPath("plana_devtools_ctrl_s_test");
        std::error_code FsError;
        std::filesystem::remove_all(TemporaryDirectory, FsError);
        std::filesystem::create_directories(TemporaryDirectory / "scenes", FsError);

        plana::runtime::RuntimeConfig SaveConfig{};
        SaveConfig.InstanceName = "plana-devtools-save-test";
        SaveConfig.Mode = plana::runtime::RuntimeMode::Headless;
        SaveConfig.Graphics = plana::runtime::GraphicsMode::Enabled;
        SaveConfig.EnableGpuValidation = true;
        SaveConfig.ContentRootDirectory = TemporaryDirectory.generic_string();
        SaveConfig.InitialScenePath.clear();
        SaveConfig.Window.Width = 320;
        SaveConfig.Window.Height = 240;

        plana::runtime::Runtime SaveEngine;
        REQUIRE(SaveEngine.Initialize(SaveConfig));

        plana::devtools::DevToolsSession SaveSession;
        REQUIRE(SaveSession.Initialize(SaveEngine));
        SaveSession.SetScenePath("engine://scenes/saved_via_ctrl_s.scene.json");
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 0ULL);

        SaveSession.InjectSaveShortcutInput();
        REQUIRE(SaveEngine.StepFrames(2) == 2);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 1ULL);
        REQUIRE(std::filesystem::exists(TemporaryDirectory / "scenes" / "saved_via_ctrl_s.scene.json"));

        SaveSession.Shutdown();
        SaveEngine.Shutdown();
        std::filesystem::remove_all(TemporaryDirectory, FsError);
    }

    Engine.Shutdown();
}

TEST_CASE("plana::devtools Shortcuts window lists every key from the tables that run them", "[devtools]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-shortcuts-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools shortcuts test");
    }

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));

    const std::vector<plana::devtools::ShortcutInfo> Rows = Session.ListShortcuts();
    const auto HasRow = [&](std::string_view Group, std::string_view Keys) {
        return std::ranges::any_of(Rows, [&](const plana::devtools::ShortcutInfo& Row) {
            return Row.Group == Group && Row.Keys == Keys && !Row.Action.empty();
        });
    };
    for (const std::string_view Keys :
         {"F1",    "F2",    "F3",     "F7", "F",  "Ctrl+Z", "Ctrl+Y", "Ctrl+D", "Delete", "Ctrl+S",   "F9", "F5",
          "Alt+P", "Pause", "Escape", "F6", "F8", "Ctrl+-", "Ctrl+=", "Ctrl+N", "Ctrl+R", "Shift+F1", "F11"}) {
        INFO(Keys);
        REQUIRE(HasRow("DevTools", Keys));
    }
    // The function keys run what the owner picked (F5 reload, F6 debug drawing, F7 / F9 step back / forward, F8 play /
    // pause).
    const auto RowStartsWith = [&](std::string_view Keys, std::string_view ActionStart) {
        return std::ranges::any_of(Rows, [&](const plana::devtools::ShortcutInfo& Row) {
            return Row.Group == "DevTools" && Row.Keys == Keys && Row.Action.starts_with(ActionStart);
        });
    };
    REQUIRE(RowStartsWith("F5", "Reload all"));
    REQUIRE(RowStartsWith("F6", "Debug drawing"));
    REQUIRE(RowStartsWith("F7", "Step back 1 tick"));
    REQUIRE(RowStartsWith("F8", "Play / pause"));
    REQUIRE(RowStartsWith("Escape", "Stop"));
    REQUIRE(RowStartsWith("F9", "Step 1 tick"));
    for (const std::string_view Keys : {"Alt+2", "Alt+3", "Alt+4", "Alt+5", "Alt+6", "Alt+7"}) {
        INFO(Keys);
        REQUIRE(HasRow("View", Keys));
    }
    REQUIRE(HasRow("Window", "F12 / PrintScreen"));
    // Game input comes from the live bindings (content/config/input_bindings.json).
    REQUIRE(HasRow("Input: Default", "KeyW"));
    REQUIRE(HasRow("Input: Default", "Space / GamepadSouth"));
    REQUIRE(HasRow("Input: FreeCamera", "KeyQ"));

    // One key runs one engine command: DevTools and View keys never collide.
    std::vector<std::string> EngineKeys;
    for (const plana::devtools::ShortcutInfo& Row : Rows) {
        if (Row.Group == "DevTools" || Row.Group == "View" || Row.Group == "Window") {
            EngineKeys.push_back(Row.Keys);
        }
    }
    std::ranges::sort(EngineKeys);
    REQUIRE(std::ranges::adjacent_find(EngineKeys) == EngineKeys.end());

    REQUIRE_FALSE(Session.IsShortcutsWindowOpen());
    Session.InjectShortcutsWindowKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Session.IsShortcutsWindowOpen());
    plana::render::ImageRgba8 Capture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);
    (void)plana::test::SaveTestImage("devtools_shortcuts_window", Capture);

    Session.InjectShortcutsWindowKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsShortcutsWindowOpen());

    const auto Validation = Engine.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Validation.ErrorCount == 0);
    REQUIRE(Validation.WarningCount == 0);

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE("plana::devtools viewport focus: game input only after a viewport click, Esc takes it back", "[devtools]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-viewport-focus-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools viewport focus test");
    }

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Engine.StepFrames(2) == 2);
    // DevTools opens with the input in DevTools, like an editor before the first click on the game view.
    REQUIRE_FALSE(Session.IsViewportFocused());

    // A headless platform never locks the mouse, so the UI keeps it even while the game has the focus.
    REQUIRE_FALSE(Engine.GetPlatform().IsMouseLocked());
    REQUIRE(Session.IsUiMouseEnabled());

    Session.FocusViewport();
    REQUIRE(Engine.StepFrames(1) == 1);
    REQUIRE(Session.IsViewportFocused());
    REQUIRE(Session.IsUiMouseEnabled());

    Session.InjectReleaseViewportFocusKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsViewportFocused());

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE(
    "plana::devtools F11 Immersive mode: the game view fills the window, F11 again brings DevTools back",
    "[devtools]"
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-immersive-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools Immersive mode test");
    }

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsImmersive());
    const plana::render::Renderer& TargetRenderer = *Engine.GetRenderer();
    // Docked between the panels and under the menu bar, the game view is smaller than the window.
    REQUIRE(TargetRenderer.GetViewportWidth() < Config.Window.Width);
    REQUIRE(TargetRenderer.GetViewportHeight() < Config.Window.Height);

    Session.InjectImmersiveKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Session.IsImmersive());
    REQUIRE(TargetRenderer.GetViewportWidth() == Config.Window.Width);
    REQUIRE(TargetRenderer.GetViewportHeight() == Config.Window.Height);
    plana::render::ImageRgba8 Capture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
    (void)plana::test::SaveTestImage("devtools_immersive", Capture);

    Session.InjectImmersiveKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsImmersive());
    REQUIRE(TargetRenderer.GetViewportWidth() < Config.Window.Width);

    const auto Validation = Engine.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Validation.ErrorCount == 0);
    REQUIRE(Validation.WarningCount == 0);

    Session.Shutdown();
    Engine.Shutdown();
}

// CI machines may lack the Korean system font, so this names a font that every Windows install has.
TEST_CASE("plana::devtools starts with a glyph font merged into the default UI font", "[devtools][font]") {
    const std::filesystem::path FontPath = "C:/Windows/Fonts/arial.ttf";
    if (!std::filesystem::is_regular_file(FontPath)) {
        SKIP("arial.ttf not found");
    }
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-font-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 640;
    Config.Window.Height = 360;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools font test");
    }

    plana::devtools::DevToolsConfig SessionConfig{};
    SessionConfig.GlyphFontPath = FontPath.string();
    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine, SessionConfig));
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);
}

TEST_CASE("plana::devtools Load Scene menu lists scenes and loads the chosen one", "[devtools]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-load-scene-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath.clear();
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools Load Scene test");
    }
    Engine.ClearWorldScene("empty");

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Session.GetScenePath() == "engine://scenes/untitled.scene.json");
    REQUIRE(Engine.StepFrames(1) == 1);

    // Committed scenes come first (sorted), then gitignored local-only scenes under engine://local/scenes/ (sorted).
    const std::vector<std::string> Scenes = Session.ListLoadableScenes();
    const auto IsLocal = [](const std::string& Path) {
        return Path.starts_with("engine://local/scenes/");
    };
    const auto LocalBegin = std::ranges::find_if(Scenes, IsLocal);
    REQUIRE(std::is_sorted(Scenes.begin(), LocalBegin));
    REQUIRE(std::is_sorted(LocalBegin, Scenes.end()));
    REQUIRE(std::all_of(Scenes.begin(), LocalBegin, [](const std::string& Path) {
        return Path.starts_with("engine://scenes/");
    }));
    REQUIRE(std::all_of(LocalBegin, Scenes.end(), IsLocal));
    const std::string Chosen = "engine://scenes/lookdev_day.scene.json";
    REQUIRE(std::ranges::find(Scenes, Chosen) != Scenes.end());
    REQUIRE(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());

    REQUIRE(Session.LoadScene(Chosen));
    REQUIRE(Session.GetScenePath() == Chosen);
    REQUIRE(!Session.GetSelectedEntity().IsValid());
    REQUIRE(Engine.StepFrames(1) == 1);
    plana::usize MeshCount = 0;
    Engine.GetWorld().Each<plana::world::MeshComponent>([&](plana::world::EntityId,
                                                            const plana::world::MeshComponent&) {
        ++MeshCount;
    });
    REQUIRE(MeshCount > 0u);

    // A failed load keeps the current scene and save path
    const plana::core::Result<void> Missing = Session.LoadScene("engine://scenes/does_not_exist.scene.json");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == plana::core::ErrorCode::InvalidData);
    REQUIRE_FALSE(Missing.error().Message.empty());
    REQUIRE(Session.GetScenePath() == Chosen);
    const plana::core::Result<void> Empty = Session.LoadScene("");
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Message == "Scene path is empty");

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE("plana::devtools StartPaused opens every scene paused until Play", "[devtools]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-start-paused-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools StartPaused test");
    }

    {
        // Without StartPaused (tests, tools) the world keeps running.
        plana::devtools::DevToolsSession Session;
        REQUIRE(Session.Initialize(Engine));
        CHECK_FALSE(Engine.IsSimulationPaused());
        Session.Shutdown();
    }

    plana::devtools::DevToolsConfig ToolsConfig{};
    ToolsConfig.StartPaused = true;
    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine, ToolsConfig));
    CHECK(Engine.IsSimulationPaused());
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsSimulationPaused());

    CHECK(Session.GetPlayState() == plana::devtools::DevToolsPlayState::Editing);

    // An entity selected while editing stays selected until Play, which clears it.
    const plana::world::EntityId Selected = Engine.GetWorld().GetAliveEntitiesSorted().front();
    Session.SelectEntity(Selected);
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK(Session.GetSelectedEntity() == Selected);

    // Play, then load another scene: it opens paused again, not yet played.
    Engine.SetSimulationPaused(false);
    CHECK(Session.GetPlayState() == plana::devtools::DevToolsPlayState::Playing);
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK_FALSE(Engine.GetWorld().IsAlive(Session.GetSelectedEntity()));
    REQUIRE(Session.LoadScene("engine://scenes/default_sandbox.scene.json"));
    CHECK(Engine.IsSimulationPaused());
    CHECK(Session.GetPlayState() == plana::devtools::DevToolsPlayState::Editing);

    // Stop (Esc) while playing: the scene file reopens, paused, and the state is Editing again.
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    Session.InjectStopKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsSimulationPaused());
    CHECK(Session.GetPlayState() == plana::devtools::DevToolsPlayState::Editing);
    CHECK(Engine.GetLoadedScenePath() == "engine://scenes/default_sandbox.scene.json");

    // Closing DevTools leaves the runtime running.
    Session.Shutdown();
    CHECK_FALSE(Engine.IsSimulationPaused());
    Engine.Shutdown();
}

TEST_CASE("plana::devtools draws from the viewer camera until Play and again after Stop", "[devtools][camera]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-viewer-camera-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/default_sandbox.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools viewer camera test");
    }
    plana::devtools::DevToolsConfig ToolsConfig{};
    ToolsConfig.StartPaused = true;
    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine, ToolsConfig));

    // Editing: the viewer camera is drawn, placed where the scene's camera is.
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.GetViewerCameraInfo().Enabled);
    CHECK(Engine.GetViewerCameraInfo().Placed);

    // Playing: the game camera.
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);

    // Stop: back to the viewer camera; closing DevTools turns it off.
    Session.InjectStopKey();
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Session.GetPlayState() == plana::devtools::DevToolsPlayState::Editing);
    CHECK(Engine.GetViewerCameraInfo().Enabled);
    Session.Shutdown();
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);
    Engine.Shutdown();
}

namespace {

// A chat state folder whose agents.json replaces the first built-in agent (the one DevTools starts) with Command,
// so these tests never launch a real AI agent.
std::filesystem::path MakeAiChatStateDirectory(std::string_view Stem, const std::vector<std::string>& Command) {
    const std::filesystem::path Directory = plana::test::MakeUniqueTemporaryPath(Stem);
    std::filesystem::remove_all(Directory);
    std::filesystem::create_directories(Directory);
    const plana::core::Json Agents = {
        {"agents",
         plana::core::Json::MakeArray(
             {{{"id", "claude"},
               {"display_name", "Test Agent"},
               {"commands", plana::core::Json::MakeArray({Command})},
               {"setup_hint", "Install the test agent."}}}
         )},
    };
    std::ofstream(Directory / "agents.json") << plana::core::ToCompactJsonText(Agents);
    return Directory;
}

plana::runtime::RuntimeConfig MakeAiChatRuntimeConfig(std::string_view InstanceName) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = std::string(InstanceName);
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 1280;
    Config.Window.Height = 720;
    return Config;
}

}  // namespace

TEST_CASE("plana::devtools AI chat connects as soon as DevTools opens", "[devtools][ai_chat]") {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(MakeAiChatRuntimeConfig("plana-devtools-ai-chat-connect-test"))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_devtools_ai_chat_connect", {PLANA_TEST_FAKE_ACP_AGENT_PATH});

    {
        plana::devtools::DevToolsConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::devtools::DevToolsSession Session;
        REQUIRE(Session.Initialize(Engine, ToolsConfig));

        // No message is typed: the window starts the agent and opens a conversation by itself.
        bool Connected = false;
        for (plana::i32 Attempt = 0; Attempt < 300 && !Connected; ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            Connected = Session.IsAiChatConnected();
            if (!Connected) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        REQUIRE(Connected);
        // The conversation id is kept so the next DevTools run continues it.
        REQUIRE(Engine.StepFrames(1) == 1);
        CHECK(std::filesystem::is_regular_file(StateDirectory / "session.json"));

        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        (void)plana::test::SaveTestImage("devtools_ai_chat_connected", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

namespace {

// Writes the conversation an earlier DevTools run saved in StateDirectory.
void WriteSavedAiChat(const std::filesystem::path& StateDirectory, std::string_view SessionId) {
    std::ofstream(StateDirectory / "session.json")
        << plana::core::ToCompactJsonText(plana::core::Json{{"agent", "claude"}, {"session_id", SessionId}});
}

[[nodiscard]] std::string ReadSavedAiChatSessionId(const std::filesystem::path& StateDirectory) {
    std::ifstream Stream(StateDirectory / "session.json");
    const std::string Text((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    return plana::core::Json::Parse(Text).value_or(plana::core::Json()).StringOr("session_id");
}

// Opens DevTools with the AI chat connecting at start, waits for the conversation and returns its saved id.
[[nodiscard]] std::string ConnectAiChatAndReadSessionId(
    plana::runtime::Runtime& Engine,
    const std::filesystem::path& StateDirectory
) {
    plana::devtools::DevToolsConfig ToolsConfig{};
    ToolsConfig.ConnectAiChatAtStart = true;
    ToolsConfig.AiChatStateDirectory = StateDirectory.string();
    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine, ToolsConfig));
    bool Connected = false;
    for (plana::i32 Attempt = 0; Attempt < 300 && !Connected; ++Attempt) {
        REQUIRE(Engine.StepFrames(1) == 1);
        Connected = Session.IsAiChatConnected();
        if (!Connected) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    REQUIRE(Connected);
    REQUIRE(Engine.StepFrames(1) == 1);
    Session.Shutdown();
    return ReadSavedAiChatSessionId(StateDirectory);
}

}  // namespace

TEST_CASE("plana::devtools AI chat starts a new conversation on a normal launch", "[devtools][ai_chat]") {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(MakeAiChatRuntimeConfig("plana-devtools-ai-chat-fresh-test"))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_devtools_ai_chat_fresh", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
    std::filesystem::create_directories(StateDirectory / "undo");
    std::ofstream(StateDirectory / "undo" / "checkpoints.json") << "{}";

    // The fake agent names every new conversation fake-session-1; continuing would keep earlier-session.
    CHECK(ConnectAiChatAndReadSessionId(Engine, StateDirectory) == "fake-session-1");
    CHECK_FALSE(std::filesystem::exists(StateDirectory / "undo"));
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::devtools AI chat continues the conversation after a rebuild and restart", "[devtools][ai_chat]") {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(MakeAiChatRuntimeConfig("plana-devtools-ai-chat-restart-test"))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_devtools_ai_chat_restart", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
    // What the restart script leaves for the restarted engine.
    std::ofstream(StateDirectory / "restart_plan.json") << plana::core::ToCompactJsonText(
        plana::core::Json{
            {"result_path", (StateDirectory / "restart_result.json").string()},
            {"scene_path", "engine://scenes/lookdev_day.scene.json"},
            {"log_path", (StateDirectory / "rebuild.log").string()}
        }
    );
    std::ofstream(StateDirectory / "restart_result.json")
        << plana::core::ToCompactJsonText(plana::core::Json{{"build_exit_code", 0}, {"engine_stopped", false}});

    CHECK(ConnectAiChatAndReadSessionId(Engine, StateDirectory) == "earlier-session");
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE(
    "plana::devtools AI chat with a missing agent shows the setup hint and the game keeps running",
    "[devtools][ai_chat]"
) {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(MakeAiChatRuntimeConfig("plana-devtools-ai-chat-missing-test"))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_devtools_ai_chat_missing", {"plana_no_such_agent_command"});

    {
        plana::devtools::DevToolsConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::devtools::DevToolsSession Session;
        REQUIRE(Session.Initialize(Engine, ToolsConfig));

        const plana::u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        REQUIRE(Engine.StepFrames(5) == 5);
        CHECK_FALSE(Session.IsAiChatConnected());
        CHECK(Engine.GetStats().SimTicksExecuted > TicksBefore);

        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        (void)plana::test::SaveTestImage("devtools_ai_chat_missing_agent", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::devtools Content Browser renders a prefab thumbnail and shows it on the tile", "[devtools][prefab]") {
    const plana::test::ScopedTemporaryDirectory GameRoot("plana_devtools_thumbnail");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    const plana::core::Json Prefab = {
        {"schema_version", 5},
        {"entities",
         plana::core::Json::MakeArray({{
             {"uuid", "5d2e8f41-7a3b-4c6d-9e10-2f3a4b5c6d7e"},
             {"name", "Crate"},
             {"components",
              {{"Transform", plana::core::Json::MakeObject()},
               {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
               {"MaterialOverride", {{"tint_color", {0.9, 0.3, 0.1, 1.0}}}}}},
         }})},
    };
    std::ofstream(GameRoot.Path / "prefabs" / "crate.prefab.json") << plana::core::ToCanonicalJsonText(Prefab);

    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-thumbnail-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.GameContentRootDirectory = GameRoot.Path.string();
    Config.CaptureDirectory = (GameRoot.Path / "captures").string();
    Config.Window.Width = 1280;
    Config.Window.Height = 720;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Content Browser thumbnail test");
    }
    Engine.ClearWorldScene("empty");
    {
        plana::devtools::DevToolsConfig ToolsConfig{};
        ToolsConfig.ThumbnailRendererPath = PLANA_TEST_CLI_PATH;
        plana::devtools::DevToolsSession Session;
        REQUIRE(Session.Initialize(Engine, ToolsConfig));

        // A headless plana renders the thumbnail in the background while DevTools keeps drawing frames.
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
        while (Session.CountShownPrefabThumbnails() == 0u && std::chrono::steady_clock::now() < Deadline) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        REQUIRE(Session.CountShownPrefabThumbnails() == 1u);

        // The cached thumbnail: named by prefab and content hash, and not just sky.
        std::filesystem::path Thumbnail;
        for (const auto& Entry : std::filesystem::directory_iterator(GameRoot.Path / "captures" / "thumbnails")) {
            Thumbnail = Entry.path();
        }
        REQUIRE(Thumbnail.filename().string().starts_with("crate-"));
        plana::render::ImageRgba8 Image{};
        REQUIRE(plana::render::LoadPng(Thumbnail, Image));
        CHECK(Image.Width == 128u);
        CHECK(plana::test::MeanLuma(Image, 48u, 48u, 80u, 80u) != plana::test::MeanLuma(Image, 0u, 0u, 8u, 8u));
        (void)plana::test::SaveTestImage("devtools_prefab_thumbnail", Image);

        // The Content Browser is docked as a tab behind Diagnostics: bring it to the front so the capture shows the
        // tiles, not Diagnostics.
        Session.BringContentBrowserToFront();
        REQUIRE(Engine.StepFrames(2) == 2);
        REQUIRE(Session.IsContentBrowserShown());
        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        (void)plana::test::SaveTestImage("devtools_content_browser", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
}

#else

TEST_CASE("plana::devtools excluded cleanly under PLANA_HEADLESS_ONLY=ON", "[devtools]") {
    SUCCEED("PLANA_HEADLESS_ONLY=ON excludes Dear ImGui and plana::devtools as required");
}

#endif
