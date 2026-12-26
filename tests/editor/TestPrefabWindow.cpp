#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "AiChatPanel.h"
#include "FileWindow.h"
#include "TestContentFiles.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "ViewportView.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr std::string_view CratePath = "game://prefabs/crate.prefab.json";

[[nodiscard]] core::Json MakeCrate() {
    return {
        {"schema_version", 5},
        {"scene_name", "crate"},
        {"entities",
         {
             {{"name", "Crate"},
              {"components",
               {{"Transform", core::Json::MakeObject()},
                {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
                {"MaterialOverride", {{"tint_color", {0.9, 0.3, 0.1, 1.0}}}}}}},
             {{"name", "Lid"},
              {"components",
               {{"Transform", {{"position", {0.0, 0.8, 0.0}}, {"scale", {0.5, 0.5, 0.5}}}},
                {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
                {"ChildOf", {{"parent", "Crate"}}}}}},
         }},
    };
}

struct PrefabTestEditor {
    test::ScopedTemporaryDirectory GameRoot{"plana_prefab_window"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    explicit PrefabTestEditor(
        std::string_view ScenePath,
        std::string EditorExecutable = "missing_editor",
        const std::filesystem::path& OtherGameRoot = {}
    ) {
        std::filesystem::create_directories(GameRoot.Path / "prefabs");
        std::ofstream(GameRoot.Path / "prefabs" / "crate.prefab.json") << core::ToCanonicalJsonText(MakeCrate());
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-prefab-window-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = (OtherGameRoot.empty() ? GameRoot.Path : OtherGameRoot).string();
        Config.CaptureDirectory = (GameRoot.Path / "captures").string();
        Config.InitialScenePath = std::string(ScenePath);
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        const editor::EditorConfig Tools{.StartPaused = true, .EditorExecutablePath = std::move(EditorExecutable)};
        Started =
            Engine.Initialize(Config).has_value() && Session.Initialize(Commands, Tools) && Engine.StepFrames(3) == 3;
    }

    ~PrefabTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    PrefabTestEditor(const PrefabTestEditor&) = delete;
    PrefabTestEditor& operator=(const PrefabTestEditor&) = delete;

    void Click(core::Vec2 At) {
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
    }

    [[nodiscard]] ui::UiNodeRect Node(std::string_view Name) const {
        const std::optional<ui::UiNodeRect> Found = Session.FindShellNode(Name);
        INFO(Name);
        return test::ValueOf(Found);
    }

    [[nodiscard]] core::Vec2 PixelsOf(const core::WorldPosition64& Point) const {
        const ui::UiNodeRect Image = Node("viewport_image");
        const editor::ViewportView View{
            .Camera = Engine.TryGetRenderer()->GetRenderCamera(),
            .MinPixels = Image.MinPixels,
            .SizePixels = Image.SizePixels,
        };
        const std::optional<core::Vec2> Pixels = View.ToPixels(Point);
        return test::ValueOf(Pixels);
    }

    void SaveImage(std::string_view Name) {
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
        test::SaveTestImage(Name, Image);
    }
};

}  // namespace

TEST_CASE("A prefab window launches with this Editor's content and its own agent port", "[editor][prefab]") {
    runtime::RuntimeConfig Config{};
    Config.ContentRootDirectory = "engine_content";
    Config.GameContentRootDirectory = "game_content";
    Config.EnableAgentIpc = true;
    Config.AgentIpcPort = 4711;
    Config.InstanceName = "main";
    Config.Window.Maximized = true;
    const platform::ProcessLaunchRequest Launch =
        editor::BuildFileWindowLaunch(Config, std::string(CratePath), "plana");
    CHECK(Launch.ExecutablePath == "plana");
    const auto ValueAfter = [&Launch](std::string_view Option) {
        const auto Found = std::ranges::find(Launch.Arguments, Option);
        return Found != Launch.Arguments.end() && std::next(Found) != Launch.Arguments.end() ? *std::next(Found)
                                                                                             : std::string{};
    };
    CHECK(ValueAfter("--scene") == CratePath);
    CHECK(ValueAfter("--content-root") == "engine_content");
    CHECK(ValueAfter("--game-content-root") == "game_content");
    for (const std::string_view Left : {"--agent-port", "--instance", "--maximized"}) {
        CHECK_FALSE(std::ranges::contains(Launch.Arguments, Left));
    }
}

TEST_CASE("The AI chat is told which prefab is open", "[editor][prefab]") {
    editor::AiChatContextInfo Info{.ScenePath = std::string(CratePath)};
    CHECK(editor::BuildAiChatContextHeader(Info).contains(std::format("scene={}", CratePath)));
    Info.PrefabRootUuid = "5d2e8f41-7a3b-4c6d-9e10-2f3a4b5c6d7e";
    const std::string Header = editor::BuildAiChatContextHeader(Info);
    CHECK(Header.contains(std::format("open prefab={} (root uuid {}", CratePath, Info.PrefabRootUuid)));
    CHECK_FALSE(Header.contains("scene="));
}

TEST_CASE("The Editor shows an open prefab without its preview stage", "[editor][prefab]") {
    PrefabTestEditor Test(CratePath);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping prefab window test");
    }
    const world::World& World = Test.Engine.GetWorld();
    CHECK(Test.Session.GetSelectedEntity() == Test.Engine.FindOpenPrefabRoot());
    Test.SaveImage("editor_prefab_window");

    const world::EntityId Lid = World.FindEntityByName("Lid");
    Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Lid).Position));
    CHECK(Test.Session.GetSelectedEntity() == Lid);
    Test.SaveImage("editor_prefab_window_part");
    Test.Click(Test.PixelsOf(core::WorldPosition64{-1.5, -0.5, 0.5}));
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    // The root starts open, so its parts are listed under it: rows are 22 px tall.
    Test.Click(Test.Node("outliner_rows").MinPixels + core::Vec2{60.0f, 22.0f + 11.0f});
    CHECK(Test.Session.GetSelectedEntity() == Lid);
}

TEST_CASE("A prefab that another window has open is closed again", "[editor][prefab]") {
    const PrefabTestEditor First(CratePath);
    if (!First.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping prefab window test");
    }
    PrefabTestEditor Second(CratePath, "missing_editor", First.GameRoot.Path);
    REQUIRE(Second.Started);
    CHECK(First.Engine.FindOpenPrefabRoot().IsValid());
    CHECK_FALSE(Second.Engine.FindOpenPrefabRoot().IsValid());
    CHECK(Second.Engine.GetLoadedScenePath().empty());
    Second.SaveImage("editor_prefab_open_elsewhere");
}

#if !defined(_WIN32)
TEST_CASE("A double click on a prefab tile opens it in one window", "[editor][prefab]") {
    const test::ScopedTemporaryDirectory Folder("plana_prefab_window_launch");
    const std::filesystem::path Script = Folder.Path / "editor.sh";
    const std::filesystem::path Opened = Folder.Path / "opened.txt";
    std::ofstream(Script) << "#!/bin/sh\ncase \"$*\" in *--editor*) echo \"$*\" >> '" << Opened.string()
                          << "' ;; *) exit 1 ;; esac\n";
    std::filesystem::permissions(Script, std::filesystem::perms::owner_all);

    PrefabTestEditor Test("engine://scenes/default_sandbox.scene.json", Script.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping prefab window test");
    }
    Test.Session.BringContentBrowserToFront();
    test::WaitForContentFiles(Test.Engine, Test.Session);
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    const ui::UiNodeRect Tile = Test.Node("tile");
    const core::Vec2 At = Tile.MinPixels + Tile.SizePixels * 0.5f;

    Test.Click(At);
    REQUIRE(Test.Engine.StepFrames(60) == 60);
    Test.Click(At);
    CHECK_FALSE(std::filesystem::exists(Opened));
    Test.Click(At);
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!std::filesystem::exists(Opened) && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(std::filesystem::exists(Opened));
    Test.SaveImage("editor_prefab_tile_opened");

    Test.Click(At);
    Test.Click(At);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::ifstream Stream(Opened);
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    CHECK(Text.contains(CratePath));
    CHECK(std::ranges::count(Text, '\n') == 1);
}
#endif
#endif
