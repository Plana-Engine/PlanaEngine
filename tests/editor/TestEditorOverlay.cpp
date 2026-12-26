#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

#if defined(PLANA_BUILD_EDITOR)

#include "FakeAiAgentSource.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AiAgentInstaller.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Sha256.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace {

#if !defined(PLANA_TEST_FAKE_ACP_AGENT_PATH)
#define PLANA_TEST_FAKE_ACP_AGENT_PATH "plana_test_fake_acp_agent"
#endif
#if !defined(PLANA_TEST_CLI_PATH)
#define PLANA_TEST_CLI_PATH "plana"
#endif

}  // namespace

TEST_CASE("plana::editor workspace composites the 3D PBR viewport cleanly", "[editor]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor composition test");
    }

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands));
    REQUIRE(Engine.TryGetRenderer()->IsViewportCompositionMode());

    REQUIRE(Engine.StepFrames(3) == 3);
    REQUIRE(Session.GetBuiltFrames() == 3);
    REQUIRE(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    const plana::world::EntityId MeshEntity = Engine.GetWorld().Find<plana::world::MeshComponent>();
    REQUIRE(MeshEntity.IsValid());
    Session.SelectEntity(MeshEntity);

    plana::render::ImageRgba8 EditorCapture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(EditorCapture, true));
    REQUIRE(EditorCapture.Width == 960);
    REQUIRE(EditorCapture.Height == 540);
    REQUIRE(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    const auto GraphJson = Engine.TryGetRenderer()->GetLastRenderGraph().Inspect();
    bool FoundSelectionOutlinePass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"].Elements()) {
        if (PassEntry.StringOr("name") == "SelectionOutlinePass") {
            FoundSelectionOutlinePass = true;
            break;
        }
    }
    REQUIRE(FoundSelectionOutlinePass);

    const plana::u32 InitialViewBindless = Engine.TryGetRenderer()->GetViewportBindlessTextureIndex();
    Engine.TryGetRenderer()->SetViewportSize(640, 360);
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Engine.TryGetRenderer()->GetViewportBindlessTextureIndex() == InitialViewBindless);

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
        Engine.TryGetRenderer()->SetUiDrawList(plana::render::UiDrawLayer::Tools, std::move(HeavyOverlay));
        REQUIRE(Engine.TryGetRenderer()->RenderFrame(false));
    }

    const auto Value = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);

    {
        const std::filesystem::path TemporaryDirectory =
            plana::test::MakeUniqueTemporaryPath("plana_editor_ctrl_s_test");
        std::error_code FsError;
        std::filesystem::remove_all(TemporaryDirectory, FsError);
        std::filesystem::create_directories(TemporaryDirectory / "scenes", FsError);
        for (const std::string_view Folder : {"editor", "fonts", "localization", "ui"}) {
            std::filesystem::copy(
                plana::test::GetContentDirectory() / Folder,
                TemporaryDirectory / Folder,
                std::filesystem::copy_options::recursive
            );
        }

        plana::runtime::RuntimeConfig SaveConfig{};
        SaveConfig.InstanceName = "plana-editor-save-test";
        SaveConfig.Mode = plana::runtime::RuntimeMode::Headless;
        SaveConfig.Graphics = plana::runtime::GraphicsMode::Enabled;
        SaveConfig.EnableGpuValidation = true;
        SaveConfig.ContentRootDirectory = TemporaryDirectory.generic_string();
        SaveConfig.InitialScenePath.clear();
        SaveConfig.Window.Width = 320;
        SaveConfig.Window.Height = 240;

        plana::runtime::Runtime SaveEngine;
        REQUIRE(SaveEngine.Initialize(SaveConfig));

        plana::agent::EditorCommandRegistry SaveCommands(SaveEngine);
        plana::editor::EditorSession SaveSession;
        REQUIRE(SaveSession.Initialize(SaveCommands));
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 0ULL);

        plana::test::PressKey(
            SaveEngine.GetPlatform(),
            plana::platform::KeyCode::KeyS,
            {plana::platform::KeyCode::LeftControl}
        );
        REQUIRE(SaveEngine.StepFrames(2) == 2);
        // The scene has no file yet, so the first save asks for one.
        REQUIRE(SaveSession.GetSavedOperationsCount() == 0ULL);
        plana::test::EraseText(SaveEngine.GetPlatform(), "engine://scenes/untitled.scene.json");
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        SaveEngine.GetPlatform().InjectTextInput("engine://scenes/saved_via_ctrl_s.scene.json");
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        SaveEngine.GetPlatform().InjectTextEditKey(plana::platform::KeyCode::Enter);
        REQUIRE(SaveEngine.StepFrames(2) == 2);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 1ULL);
        REQUIRE(std::filesystem::exists(TemporaryDirectory / "scenes" / "saved_via_ctrl_s.scene.json"));
        REQUIRE(SaveEngine.GetLoadedScenePath() == "engine://scenes/saved_via_ctrl_s.scene.json");

        SaveSession.Shutdown();
        SaveEngine.Shutdown();
        std::filesystem::remove_all(TemporaryDirectory, FsError);
    }

    Engine.Shutdown();
}

TEST_CASE("plana::editor viewport focus: the game takes every key until Shift+F1 or Shift+Esc", "[editor]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-viewport-focus-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands));
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsViewportFocused());

    REQUIRE_FALSE(Engine.GetPlatform().IsMouseLocked());

    Session.FocusViewport();
    REQUIRE(Engine.StepFrames(1) == 1);
    REQUIRE(Session.IsViewportFocused());
    REQUIRE_FALSE(Engine.GetPlatform().IsMouseLocked());

    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F1, {plana::platform::KeyCode::LeftShift});
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsViewportFocused());

    REQUIRE(Session.GetPlayState() == plana::editor::EditorPlayState::Playing);
    Session.FocusViewport();
    for (const plana::platform::KeyCode Key : {plana::platform::KeyCode::F8, plana::platform::KeyCode::Escape}) {
        INFO(plana::core::EnumName(Key));
        plana::test::PressKey(Engine.GetPlatform(), Key);
        REQUIRE(Engine.StepFrames(2) == 2);
        CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Playing);
        CHECK(Session.IsViewportFocused());
    }
    for (const plana::editor::EditorPlayState Expected :
         {plana::editor::EditorPlayState::Paused, plana::editor::EditorPlayState::Playing}) {
        plana::test::PressKey(
            Engine.GetPlatform(),
            plana::platform::KeyCode::F8,
            {plana::platform::KeyCode::LeftShift}
        );
        REQUIRE(Engine.StepFrames(2) == 2);
        CHECK(Session.GetPlayState() == Expected);
        CHECK(Session.IsViewportFocused());
    }
    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F1, {plana::platform::KeyCode::LeftShift});
    REQUIRE(Engine.StepFrames(2) == 2);
    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Paused);

    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2);
    Session.FocusViewport();
    plana::test::PressKey(
        Engine.GetPlatform(),
        plana::platform::KeyCode::Escape,
        {plana::platform::KeyCode::LeftShift}
    );
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Editing);
    CHECK_FALSE(Session.IsViewportFocused());

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE(
    "plana::editor Immersive mode: Alt+Enter fills the window with the game view, again brings Editor back",
    "[editor]"
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-immersive-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor Immersive mode test");
    }

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands));
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsImmersive());
    const plana::render::Renderer& TargetRenderer = *Engine.TryGetRenderer();
    REQUIRE(TargetRenderer.GetViewportWidth() < Config.Window.Width);
    REQUIRE(TargetRenderer.GetViewportHeight() < Config.Window.Height);

    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::Enter, {plana::platform::KeyCode::LeftAlt});
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Session.IsImmersive());
    REQUIRE(TargetRenderer.GetViewportWidth() == Config.Window.Width);
    REQUIRE(TargetRenderer.GetViewportHeight() == Config.Window.Height);
    plana::render::ImageRgba8 Capture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
    plana::test::SaveTestImage("editor_immersive", Capture);

    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::Enter, {plana::platform::KeyCode::LeftAlt});
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE_FALSE(Session.IsImmersive());
    REQUIRE(TargetRenderer.GetViewportWidth() < Config.Window.Width);

    const auto Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Validation.ErrorCount == 0);
    REQUIRE(Validation.WarningCount == 0);

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE("plana::editor Load Scene menu lists scenes and loads the chosen one", "[editor]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-load-scene-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath.clear();
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("empty");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands));
    REQUIRE(Engine.GetLoadedScenePath().empty());
    REQUIRE(Engine.StepFrames(1) == 1);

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
    REQUIRE(Engine.GetLoadedScenePath() == Chosen);
    REQUIRE(!Session.GetSelectedEntity().IsValid());
    REQUIRE(Engine.StepFrames(1) == 1);
    plana::usize MeshCount = 0;
    Engine.GetWorld().Each<plana::world::MeshComponent>([&](plana::world::EntityId,
                                                            const plana::world::MeshComponent&) {
        ++MeshCount;
    });
    REQUIRE(MeshCount > 0u);

    const plana::core::Result<void> Missing = Session.LoadScene("engine://scenes/does_not_exist.scene.json");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == plana::core::ErrorCode::InvalidData);
    REQUIRE_FALSE(Missing.error().Message.empty());
    REQUIRE(Engine.GetLoadedScenePath() == Chosen);
    const plana::core::Result<void> Empty = Session.LoadScene("");
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Message == "Scene path is empty");

    Session.Shutdown();
    Engine.Shutdown();
}

TEST_CASE("plana::editor StartPaused opens every scene paused until Play", "[editor]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-start-paused-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    {
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands));
        CHECK_FALSE(Engine.IsSimulationPaused());
        Session.Shutdown();
    }

    plana::editor::EditorConfig ToolsConfig{};
    ToolsConfig.StartPaused = true;
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, ToolsConfig));
    CHECK(Engine.IsSimulationPaused());
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsSimulationPaused());

    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Editing);

    const plana::world::EntityId Selected = Engine.GetWorld().GetAliveEntitiesSorted().front();
    Session.SelectEntity(Selected);
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK(Session.GetSelectedEntity() == Selected);

    Engine.SetSimulationPaused(false);
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Playing);
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK(Session.GetSelectedEntity() == Selected);
    REQUIRE(Session.LoadScene("engine://scenes/default_sandbox.scene.json"));
    CHECK(Engine.IsSimulationPaused());
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Editing);

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    plana::test::PressKey(
        Engine.GetPlatform(),
        plana::platform::KeyCode::Escape,
        {plana::platform::KeyCode::LeftShift}
    );
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsSimulationPaused());
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Editing);
    CHECK(Engine.GetLoadedScenePath() == "engine://scenes/default_sandbox.scene.json");

    Session.Shutdown();
    CHECK_FALSE(Engine.IsSimulationPaused());
    Engine.Shutdown();
}

TEST_CASE(
    "plana::editor draws from the viewer camera until Play and again after Stop, not while paused",
    "[editor][camera]"
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-viewer-camera-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/default_sandbox.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewer camera test");
    }
    plana::editor::EditorConfig ToolsConfig{};
    ToolsConfig.StartPaused = true;
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, ToolsConfig));

    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.GetViewerCameraInfo().Enabled);
    CHECK(Engine.GetViewerCameraInfo().Placed);

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);

    // Pause keeps drawing from the game's camera, and one step moves the game one tick in that view.
    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Paused);
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);
    // The paused engine still runs its ticks with no time passing; a step lets exactly one of them move time.
    const auto MovingTicks = [&Engine](plana::i32 Frames) {
        plana::i32 Moving = 0;
        for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(Engine.StepFrames(1) == 1);
            const auto* Time = Engine.GetWorld().TryGetResource<plana::world::FixedTime>();
            Moving += (Time != nullptr && Time->DeltaSec > 0.0f) ? 1 : 0;
        }
        return Moving;
    };
    CHECK(MovingTicks(3) == 0);
    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::F9);
    CHECK(MovingTicks(3) == 1);
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);

    plana::test::PressKey(
        Engine.GetPlatform(),
        plana::platform::KeyCode::Escape,
        {plana::platform::KeyCode::LeftShift}
    );
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Session.GetPlayState() == plana::editor::EditorPlayState::Editing);
    CHECK(Engine.GetViewerCameraInfo().Enabled);
    Session.Shutdown();
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);
    Engine.Shutdown();
}

TEST_CASE("plana::editor F moves the viewer camera to the selected entity", "[editor][camera]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor-focus-selection-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/default_sandbox.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    plana::editor::EditorConfig ToolsConfig{};
    ToolsConfig.StartPaused = true;
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, ToolsConfig));
    REQUIRE(Engine.StepFrames(2) == 2);

    plana::world::EntityId Target{};
    std::as_const(Engine.GetWorld())
        .Each<plana::world::NameComponent>([&](plana::world::EntityId Entity, const plana::world::NameComponent& Name) {
            if (Name.Name == "CenterBox") {
                Target = Entity;
            }
        });
    REQUIRE(Target.IsValid());
    const auto* const Box = Engine.GetWorld().TryGet<plana::world::GlobalTransformComponent>(Target);
    REQUIRE(Box != nullptr);
    const plana::core::WorldPosition64 BoxCenter = Box->Position;
    const plana::core::WorldPosition64 Start = Engine.GetViewerCameraInfo().Position;

    Session.SelectEntity(Target);
    plana::test::PressKey(Engine.GetPlatform(), plana::platform::KeyCode::KeyF);
    REQUIRE(Engine.StepFrames(2) == 2);
    const plana::runtime::ViewerCameraInfo Focused = Engine.GetViewerCameraInfo();
    CHECK(Focused.Enabled);
    CHECK(Focused.Position.DistanceTo(Start) > 1.0);
    const plana::core::Vec3 Forward = glm::normalize(Focused.Rotation * plana::core::Axis::Forward);
    const plana::core::Vec3 ToBox = plana::core::Vec3{BoxCenter.OffsetFrom(Focused.Position)};
    CHECK(glm::dot(Forward, glm::normalize(ToBox)) > 0.999f);
    // Box half diagonal (0.866 x 1.3 m) fills the 55 degree default view: 2.44 m away.
    CHECK(glm::length(ToBox) > 2.3f);
    CHECK(glm::length(ToBox) < 2.6f);

    Session.Shutdown();
    Engine.Shutdown();
}

namespace {

std::filesystem::path MakeAiChatStateDirectory(
    std::string_view Stem,
    const std::vector<std::string>& Command,
    std::string_view RegistryId = {}
) {
    const std::filesystem::path Directory = plana::test::MakeUniqueTemporaryPath(Stem);
    std::filesystem::remove_all(Directory);
    std::filesystem::create_directories(Directory);
    const plana::core::Json Agents = {
        {"agents",
         plana::core::Json::MakeArray(
             {{{"id", "claude"},
               {"display_name", "Test Agent"},
               {"commands", plana::core::Json::MakeArray({Command})},
               {"registry_id", RegistryId},
               {"setup_hint", "Install the test agent."}}}
         )},
    };
    std::ofstream(Directory / "agents.json") << plana::core::ToCompactJsonText(Agents);
    return Directory;
}

// The directory the agent servers of this process announce themselves in, instead of the user's own one.
class ScopedAgentTokenDirectory final {
public:
    ScopedAgentTokenDirectory() {
        Set(Directory.Path.string());
    }
    ~ScopedAgentTokenDirectory() {
        Set({});
    }
    ScopedAgentTokenDirectory(const ScopedAgentTokenDirectory&) = delete;
    ScopedAgentTokenDirectory& operator=(const ScopedAgentTokenDirectory&) = delete;

    [[nodiscard]] bool HasAnnouncedServer() const {
        const std::filesystem::directory_iterator Files(Directory.Path);
        return std::ranges::any_of(Files, [](const std::filesystem::directory_entry& File) {
            return File.path().extension() == ".token";
        });
    }

private:
    static void Set(const std::string& Path) {
#if defined(_WIN32)
        CHECK(_putenv_s("PLANA_AGENT_TOKEN_DIR", Path.c_str()) == 0);
#else
        CHECK(setenv("PLANA_AGENT_TOKEN_DIR", Path.c_str(), 1) == 0);
#endif
    }

    plana::test::ScopedTemporaryDirectory Directory{"plana_editor_agent_tokens"};
};

plana::runtime::RuntimeConfig MakeAiChatRuntimeConfig(
    std::string_view InstanceName,
    plana::runtime::GraphicsMode Graphics = plana::runtime::GraphicsMode::Disabled
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = std::string(InstanceName);
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = Graphics;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 1280;
    Config.Window.Height = 720;
    return Config;
}

}  // namespace

TEST_CASE("plana::editor AI chat connects as soon as Editor opens", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(
            MakeAiChatRuntimeConfig("plana-editor-ai-chat-connect-test", plana::runtime::GraphicsMode::Enabled)
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_connect", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    const ScopedAgentTokenDirectory AgentTokens;

    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));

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
        CHECK(std::filesystem::is_regular_file(StateDirectory / "session.json"));
        CHECK_FALSE(AgentTokens.HasAnnouncedServer());  // an outside session would be taken for the chat

        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        plana::test::SaveTestImage("editor_ai_chat_connected", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor AI chat Connect button starts the agent", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-button-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_button", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));
        REQUIRE(Engine.StepFrames(2) == 2);
        REQUIRE_FALSE(Session.IsAiChatConnected());

        const std::optional<plana::ui::UiNodeRect> Button = Session.FindShellNode("chat_button");
        REQUIRE(Button.has_value());
        const plana::ui::UiNodeRect Rect = Button.value_or(plana::ui::UiNodeRect{});
        const plana::core::Vec2 At = Rect.MinPixels + (Rect.SizePixels * 0.5f);
        for (const bool Down : {true, false}) {
            plana::platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(plana::platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(plana::platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
        bool Connected = false;
        for (plana::i32 Attempt = 0; Attempt < 300 && !Connected; ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            Connected = Session.IsAiChatConnected();
            if (!Connected) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        CHECK(Connected);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE(
    "plana::editor AI chat folds a finished reply's steps and shows how full the context is",
    "[editor][ai_chat]"
) {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(
            MakeAiChatRuntimeConfig("plana-editor-ai-chat-steps-test", plana::runtime::GraphicsMode::Enabled)
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_steps", {PLANA_TEST_FAKE_ACP_AGENT_PATH, "--system-prompt"});
    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.StartPaused = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));
        REQUIRE(Engine.StepFrames(2) == 2);

        const auto Click = [&](std::string_view Name) {
            const plana::ui::UiNodeRect Rect = plana::test::ValueOf(Session.FindShellNode(Name));
            for (const bool Down : {true, false}) {
                plana::platform::InputFrame Frame{};
                Frame.PointerPosition = Rect.MinPixels + (Rect.SizePixels * 0.5f);
                Frame.SetKeyDown(plana::platform::KeyCode::MouseLeft, Down);
                Frame.RecordKeyEvent(plana::platform::KeyCode::MouseLeft, Down);
                Engine.GetPlatform().InjectInput(Frame);
                REQUIRE(Engine.StepFrames(1) == 1);
            }
            REQUIRE(Engine.StepFrames(2) == 2);
        };
        const auto CaptureRows = [&](std::string_view Name) {
            plana::render::ImageRgba8 Capture{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
            plana::test::SaveTestImage(Name, Capture);
            const plana::ui::UiNodeRect Rows = plana::test::ValueOf(Session.FindShellNode("chat_rows"));
            std::vector<plana::u8> Pixels;
            for (auto Y = static_cast<std::size_t>(Rows.MinPixels.y);
                 Y < static_cast<std::size_t>(Rows.MinPixels.y + Rows.SizePixels.y);
                 ++Y) {
                const std::size_t Begin = ((Y * Capture.Width) + static_cast<std::size_t>(Rows.MinPixels.x)) * 4u;
                const std::size_t Size = static_cast<std::size_t>(Rows.SizePixels.x) * 4u;
                Pixels.insert(
                    Pixels.end(),
                    Capture.Pixels.begin() + static_cast<std::ptrdiff_t>(Begin),
                    Capture.Pixels.begin() + static_cast<std::ptrdiff_t>(Begin + Size)
                );
            }
            return Pixels;
        };

        CHECK_FALSE(Session.FindShellNode("chat_context").has_value());
        Click("chat_input");
        Engine.GetPlatform().InjectTextInput("do it in steps");
        Engine.GetPlatform().InjectTextEditKey(plana::platform::KeyCode::Enter);
        for (plana::i32 Attempt = 0; Attempt < 300 && !Session.FindShellNode("chat_context").has_value(); ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(Session.FindShellNode("chat_context").has_value());
        REQUIRE(Engine.StepFrames(10) == 10);

        // The only row with details is the folded steps; opening it keeps the conversation where it was.
        const plana::core::Vec2 Folded = plana::test::ValueOf(Session.FindShellNode("header")).MinPixels;
        Click("header");
        const std::vector<plana::u8> Opened = CaptureRows("editor_ai_chat_steps_opened");
        CHECK(plana::test::ValueOf(Session.FindShellNode("header")).MinPixels == Folded);
        Click("header");
        const std::vector<plana::u8> Closed = CaptureRows("editor_ai_chat_steps_folded");
        CHECK(Opened != Closed);
        Click("header");
        CHECK(CaptureRows("editor_ai_chat_steps_reopened") == Opened);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

namespace {

void WriteSavedAiChat(const std::filesystem::path& StateDirectory, std::string_view SessionId) {
    std::ofstream(StateDirectory / "session.json")
        << plana::core::ToCompactJsonText(plana::core::Json{{"agent", "claude"}, {"session_id", SessionId}});
}

[[nodiscard]] std::string ReadSavedAiChatSessionId(const std::filesystem::path& StateDirectory) {
    std::ifstream Stream(StateDirectory / "session.json");
    const std::string Text((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    return plana::test::ValueOf(plana::core::Json::Parse(Text)).StringOr("session_id");
}

[[nodiscard]] std::string ConnectAiChatAndReadSessionId(
    plana::runtime::Runtime& Engine,
    const std::filesystem::path& StateDirectory,
    plana::editor::EditorConfig ToolsConfig = {}
) {
    ToolsConfig.ConnectAiChatAtStart = true;
    ToolsConfig.AiChatStateDirectory = StateDirectory.string();
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, ToolsConfig));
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

TEST_CASE("plana::editor AI chat starts a new conversation on a normal launch", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-fresh-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_fresh", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
    std::filesystem::create_directories(StateDirectory / "undo");
    std::ofstream(StateDirectory / "undo" / "checkpoints.json") << "{}";

    CHECK(ConnectAiChatAndReadSessionId(Engine, StateDirectory) == "fake-session-1");
    CHECK_FALSE(std::filesystem::exists(StateDirectory / "undo"));
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor AI chat continues the conversation after a rebuild and restart", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-restart-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_restart", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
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

TEST_CASE("plana::editor AI chat says which of the files it kept over a restart is broken", "[editor][ai_chat]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-broken-files-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_broken_files", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
    std::filesystem::create_directories(StateDirectory / "undo");
    std::ofstream(StateDirectory / "restart_plan.json") << plana::core::ToCompactJsonText(
        plana::core::Json{
            {"result_path", (StateDirectory / "restart_result.json").string()},
            {"log_path", (StateDirectory / "rebuild.log").string()}
        }
    );
    std::string Broken;
    SECTION("the undo of its replies") {
        std::ofstream(StateDirectory / "restart_result.json")
            << plana::core::ToCompactJsonText(plana::core::Json{{"build_exit_code", 0}, {"engine_stopped", false}});
        Broken = "checkpoints.json";
        std::ofstream(StateDirectory / "undo" / Broken) << "{ half written";
    }
    SECTION("the result of the build") {
        Broken = "restart_result.json";
        std::ofstream(StateDirectory / Broken) << "{ half written";
    }

    CHECK(ConnectAiChatAndReadSessionId(Engine, StateDirectory) == "earlier-session");
    CHECK(std::filesystem::exists(StateDirectory / "undo"));
    const plana::core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(0, plana::core::LogLevel::Warn, 256);
    CHECK(std::ranges::any_of(Logs.Entries, [&Broken](const plana::core::LogHistoryEntry& Entry) {
        return Entry.Message.contains(Broken);
    }));
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor goes on after a crash: the conversation and the unsaved edits", "[editor][ai_chat][crash]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-after-crash-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_after_crash", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    WriteSavedAiChat(StateDirectory, "earlier-session");
    {
        plana::agent::EditorCommandRegistry Commands(Engine);
        Commands.GetUnsavedEditsFile().Open(StateDirectory / "unsaved_edits_engine.json");
        REQUIRE(Commands.Invoke("entity_spawn", {{"name", "Kept"}}, plana::agent::EditSource::Human()).has_value());
        Commands.KeepUnsavedEdits({});
    }
    REQUIRE(Engine.LoadScene("engine://scenes/lookdev_day.scene.json"));
    REQUIRE(Engine.GetSceneEdits().IsEmpty());

    const plana::editor::EditorConfig AfterCrash{.KeepUnsavedEdits = true, .CrashedProcess = 4711};
    CHECK(ConnectAiChatAndReadSessionId(Engine, StateDirectory, AfterCrash) == "earlier-session");
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE(
    "plana::editor AI chat with a missing agent shows the setup hint and the game keeps running",
    "[editor][ai_chat]"
) {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(
            MakeAiChatRuntimeConfig("plana-editor-ai-chat-missing-test", plana::runtime::GraphicsMode::Enabled)
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor AI chat test");
    }
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_missing", {"plana_no_such_agent_command"});

    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));

        const plana::u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        REQUIRE(Engine.StepFrames(5) == 5);
        CHECK_FALSE(Session.IsAiChatConnected());
        CHECK(Engine.GetStats().SimTicksExecuted > TicksBefore);

        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        plana::test::SaveTestImage("editor_ai_chat_missing_agent", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor AI chat downloads the AI that was picked and connects to it", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-download-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_download", {"plana_no_such_agent_command"}, "ready");
    const plana::test::ScopedTemporaryDirectory AgentFolder("plana_editor_ai_agents");
    const std::vector<plana::u8> Program =
        plana::test::ValueOf(plana::platform::ReadFileBytes(PLANA_TEST_FAKE_ACP_AGENT_PATH));
    plana::test::FakeInternet Internet;
    Internet.Registry = plana::test::MakeAiAgentRegistry("1.0", plana::platform::Sha256Hex(Program));
    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        ToolsConfig.AiAgents = std::make_shared<plana::agent::AiAgentInstaller>(
            AgentFolder.Path,
            std::make_unique<plana::test::FakeAiAgentSource>(Internet)
        );
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));
        const auto StepUntil = [&Engine](const auto& IsDone) {
            for (plana::i32 Attempt = 0; Attempt < 300 && !IsDone(); ++Attempt) {
                REQUIRE(Engine.StepFrames(1) == 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            REQUIRE(IsDone());
        };
        const auto Click = [&Engine, &Session](std::string_view Node) {
            const plana::ui::UiNodeRect Rect = plana::test::ValueOf(Session.FindShellNode(Node));
            for (const bool Down : {true, false}) {
                plana::platform::InputFrame Frame{};
                Frame.PointerPosition = Rect.MinPixels + (Rect.SizePixels * 0.5f);
                Frame.SetKeyDown(plana::platform::KeyCode::MouseLeft, Down);
                Frame.RecordKeyEvent(plana::platform::KeyCode::MouseLeft, Down);
                Engine.GetPlatform().InjectInput(Frame);
                REQUIRE(Engine.StepFrames(1) == 1);
            }
        };
        const auto FinishDownload = [&Engine, &StepUntil, &ToolsConfig] {
            REQUIRE(Engine.StepFrames(2) == 2);
            StepUntil([&ToolsConfig] {
                return !ToolsConfig.AiAgents->IsRunning();
            });
            REQUIRE(Engine.StepFrames(2) == 2);
        };

        // The registry names a file that is not there.
        StepUntil([&Session] {
            return Session.FindShellNode("choice").has_value();
        });
        REQUIRE(Engine.StepFrames(1) == 1);
        Click("choice");
        FinishDownload();
        CHECK_FALSE(Session.IsAiChatConnected());

        Internet.Files["https://a.test/1.0/ready.exe"] = std::string(Program.begin(), Program.end());
        Internet.HangsDownloading = true;
        Click("chat_button");
        StepUntil([&ToolsConfig, &Program] {
            return ToolsConfig.AiAgents->GetProgress().DownloadedBytes == Program.size();
        });
        REQUIRE(Engine.StepFrames(1) == 1);
        Click("chat_button");
        FinishDownload();
        CHECK_FALSE(Session.IsAiChatConnected());
        CHECK_FALSE(ToolsConfig.AiAgents->FindInstalled("ready").has_value());

        Internet.HangsDownloading = false;
        Click("chat_button");
        StepUntil([&Session] {
            return Session.IsAiChatConnected();
        });
        CHECK(ToolsConfig.AiAgents->FindInstalled("ready").has_value());
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor AI chat does not hand one agent's conversation to another", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeAiChatRuntimeConfig("plana-editor-ai-chat-switch-test")));
    const std::filesystem::path StateDirectory =
        MakeAiChatStateDirectory("plana_editor_ai_chat_switch", {PLANA_TEST_FAKE_ACP_AGENT_PATH});
    const auto MakeAgent = [](std::string_view Id, const std::vector<std::string>& Command) {
        return plana::core::Json{{"id", Id}, {"commands", plana::core::Json::MakeArray({Command})}};
    };
    // The second agent opens no conversation of its own, so what is saved stays what the switch left.
    std::ofstream(StateDirectory / "agents.json") << plana::core::ToCompactJsonText(
        plana::core::Json{
            {"agents",
             plana::core::Json::MakeArray(
                 {MakeAgent("claude", {PLANA_TEST_FAKE_ACP_AGENT_PATH}),
                  MakeAgent("codex", {PLANA_TEST_FAKE_ACP_AGENT_PATH, "--require-login"})}
             )}
        }
    );
    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));
        for (plana::i32 Attempt = 0; Attempt < 300 && !Session.IsAiChatConnected(); ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(Session.IsAiChatConnected());
        REQUIRE(ReadSavedAiChatSessionId(StateDirectory) == "fake-session-1");

        const auto Click = [&Engine, &Session](std::string_view Node) {
            const plana::ui::UiNodeRect Rect = plana::test::ValueOf(Session.FindShellNode(Node));
            for (const bool Down : {true, false}) {
                plana::platform::InputFrame Frame{};
                Frame.PointerPosition = Rect.MinPixels + (Rect.SizePixels * 0.5f);
                Frame.SetKeyDown(plana::platform::KeyCode::MouseLeft, Down);
                Frame.RecordKeyEvent(plana::platform::KeyCode::MouseLeft, Down);
                Engine.GetPlatform().InjectInput(Frame);
                REQUIRE(Engine.StepFrames(1) == 1);
            }
            REQUIRE(Engine.StepFrames(2) == 2);
        };
        Click("chat_agent");
        Engine.GetPlatform().InjectTextInput("codex");
        REQUIRE(Engine.StepFrames(2) == 2);
        Engine.GetPlatform().InjectTextEditKey(plana::platform::KeyCode::Enter);
        REQUIRE(Engine.StepFrames(2) == 2);
        for (plana::i32 Attempt = 0; Attempt < 300 && !Session.FindShellNode("choice").has_value(); ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(Session.FindShellNode("choice").has_value());
        CHECK(ReadSavedAiChatSessionId(StateDirectory).empty());
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor AI chat asks which AI to use and how to sign in", "[editor][ai_chat]") {
    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(
            MakeAiChatRuntimeConfig("plana-editor-ai-chat-choose-test", plana::runtime::GraphicsMode::Enabled)
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor AI chat test");
    }
    std::filesystem::path StateDirectory;
    std::string_view ImageName;
    SECTION("an agent that is not on this PC yet") {
        StateDirectory =
            MakeAiChatStateDirectory("plana_editor_ai_chat_choose", {"plana_no_such_agent_command"}, "test-acp");
        ImageName = "editor_ai_chat_choose_agent";
    }
    SECTION("an agent without an account") {
        StateDirectory = MakeAiChatStateDirectory(
            "plana_editor_ai_chat_sign_in",
            {PLANA_TEST_FAKE_ACP_AGENT_PATH, "--require-login"}
        );
        ImageName = "editor_ai_chat_sign_in";
    }
    {
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.AiChatStateDirectory = StateDirectory.string();
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));
        for (plana::i32 Attempt = 0; Attempt < 300 && !Session.FindShellNode("choice").has_value(); ++Attempt) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(Session.FindShellNode("choice").has_value());
        CHECK_FALSE(Session.IsAiChatConnected());
        REQUIRE(Engine.StepFrames(2) == 2);
        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        plana::test::SaveTestImage(ImageName, Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
    std::filesystem::remove_all(StateDirectory);
}

TEST_CASE("plana::editor Content Browser renders a prefab thumbnail and shows it on the tile", "[editor][prefab]") {
    const plana::test::ScopedTemporaryDirectory GameRoot("plana_editor_thumbnail");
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
    Config.InstanceName = "plana-editor-thumbnail-test";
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
        plana::editor::EditorConfig ToolsConfig{};
        ToolsConfig.EditorExecutablePath = PLANA_TEST_CLI_PATH;
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));

        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
        while (Session.CountShownPrefabThumbnails() == 0u && std::chrono::steady_clock::now() < Deadline) {
            REQUIRE(Engine.StepFrames(1) == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        REQUIRE(Session.CountShownPrefabThumbnails() == 1u);

        std::filesystem::path Thumbnail;
        for (const auto& Entry : std::filesystem::directory_iterator(GameRoot.Path / "captures" / "thumbnails")) {
            Thumbnail = Entry.path();
        }
        REQUIRE(Thumbnail.filename().string().starts_with("crate-"));
        const plana::core::Result<plana::render::ImageRgba8> ImageLoaded = plana::render::LoadPng(Thumbnail);
        REQUIRE(ImageLoaded);
        const plana::render::ImageRgba8& Image = *ImageLoaded;
        CHECK(Image.Width == 128u);
        CHECK(plana::test::MeanLuma(Image, 48u, 48u, 80u, 80u) != plana::test::MeanLuma(Image, 0u, 0u, 8u, 8u));
        plana::test::SaveTestImage("editor_prefab_thumbnail", Image);

        Session.BringContentBrowserToFront();
        REQUIRE(Engine.StepFrames(2) == 2);
        REQUIRE(Session.IsContentBrowserShown());
        plana::render::ImageRgba8 Capture{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Capture, true));
        plana::test::SaveTestImage("editor_content_browser", Capture);
        Session.Shutdown();
    }
    Engine.Shutdown();
}
#endif
