// The Details panel's button that opens the selected instance's prefab in its own Editor window.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR) && !defined(_WIN32)
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("The Details panel opens the prefab of the selected instance", "[editor][prefab]") {
    constexpr std::string_view PostPath = "game://prefabs/post.prefab.json";
    const test::ScopedTemporaryDirectory Folder("plana_details_open_prefab");
    const std::filesystem::path Script = Folder.Path / "editor.sh";
    const std::filesystem::path Opened = Folder.Path / "opened.txt";
    // The thumbnails run the Editor's program too, without --editor.
    std::ofstream(Script) << "#!/bin/sh\ncase \"$*\" in *--editor*) echo \"$*\" >> '" << Opened.string()
                          << "' ;; *) exit 1 ;; esac\n";
    std::filesystem::permissions(Script, std::filesystem::perms::owner_all);
    std::filesystem::create_directories(Folder.Path / "game" / "prefabs");
    std::ofstream(Folder.Path / "game" / "prefabs" / "post.prefab.json") << core::ToCanonicalJsonText(
        core::Json{
            {"schema_version", 5},
            {"scene_name", "post"},
            {"entities",
             {{{"name", "Post"},
               {"components",
                {{"Transform", core::Json::MakeObject()},
                 {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}}}},
        }
    );

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-details-open-prefab-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.GameContentRootDirectory = (Folder.Path / "game").string();
    Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
    Config.Window.Width = 1280;
    Config.Window.Height = 720;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Details prefab test");
    }
    {
        agent::EditorCommandRegistry Commands(Engine);
        editor::EditorSession Session;
        REQUIRE(Session.Initialize(
            Commands,
            editor::EditorConfig{.StartPaused = true, .EditorExecutablePath = Script.string()}
        ));
        REQUIRE(Commands.Invoke("entity_spawn", {{"name", "NoPrefab"}}, agent::EditSource::Human()));
        REQUIRE(Engine.StepFrames(1) == 1);
        Session.SelectEntity(Engine.GetWorld().FindEntityByName("NoPrefab"));
        REQUIRE(Engine.StepFrames(2) == 2);
        CHECK_FALSE(Session.FindShellNode("open_prefab").has_value());

        REQUIRE(Commands.Invoke(
            "prefab_spawn",
            {{"prefab", PostPath}, {"position", {0.0, 0.0, 0.0}}},
            agent::EditSource::Human()
        ));
        REQUIRE(Engine.StepFrames(1) == 1);
        const world::EntityId Post = Engine.GetWorld().FindEntityByName("Post");
        REQUIRE(Post.IsValid());
        Session.SelectEntity(Post);
        REQUIRE(Engine.StepFrames(2) == 2);

        const ui::UiNodeRect Button = test::ValueOf(Session.FindShellNode("open_prefab"));
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = Button.MinPixels + (Button.SizePixels * 0.5f);
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!std::filesystem::exists(Opened) && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::ifstream Stream(Opened);
        const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
        CHECK(Text.contains(PostPath));
        Session.Shutdown();
    }
    Engine.Shutdown();
}

#endif
