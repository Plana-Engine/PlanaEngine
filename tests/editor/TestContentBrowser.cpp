#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ContentBrowser.h"
#include "EditorSessionState.h"
#include "EditorShell.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"

using namespace plana;

TEST_CASE("plana::editor Content Browser shows added, changed and deleted files by itself", "[editor][prefab]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_content_browser");
    const std::filesystem::path Effects = GameRoot.Path / "particles";
    const std::filesystem::path Pictures = GameRoot.Path / "captures" / "thumbnails";
    std::filesystem::create_directories(Effects);
    std::filesystem::create_directories(Pictures);
    const auto Write = [&](std::string_view Name, std::string_view Text) {
        std::ofstream(Effects / Name, std::ios::binary) << Text;
    };
    Write("fire.particle.json", "{}");

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-content-browser-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Required;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.GameContentRootDirectory = GameRoot.Path.string();
    Config.CaptureDirectory = (GameRoot.Path / "captures").string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Content Browser test");
    }
    {
        agent::EditorCommandRegistry Commands(Engine);
        editor::EditorShell Shell;
        editor::EditorSession::ImplState Session{editor::EditorConfig{}};
        Session.RegisterActions();
        const auto ActionNames = std::views::keys(Session.ActionHandlers);
        REQUIRE(Shell.Initialize(Engine, {ActionNames.begin(), ActionNames.end()}));
        const rhi::SamplerHandle Sampler = Engine.TryGetRenderer()->GetDevice().CreateSampler({});
        std::string OpenedScene;
        editor::ContentBrowserPanel
            Browser(Commands, Shell, Sampler, "no_such_program", false, [&OpenedScene](const std::string& Path) {
                OpenedScene = Path;
            });

        const auto ListTiles = [&] {
            std::vector<std::string> Paths;
            for (const editor::EditorContentItem& Tile : Shell.GetResource<editor::EditorContentResource>().Tiles) {
                Paths.push_back(Tile.Path);
            }
            return Paths;
        };
        const auto WaitFor = [&](const auto& Reached) {
            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!Reached() && std::chrono::steady_clock::now() < Deadline) {
                REQUIRE(Browser.Update(true, 0.1));
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return Reached();
        };
        const auto WaitForTiles = [&](const std::vector<std::string>& Paths) {
            return WaitFor([&] {
                return ListTiles() == Paths;
            });
        };

        CHECK(WaitForTiles({"game://particles/fire.particle.json"}));
        Write("smoke.particle.json", "{}");
        CHECK(WaitForTiles({"game://particles/fire.particle.json", "game://particles/smoke.particle.json"}));
        std::filesystem::remove(Effects / "smoke.particle.json");
        CHECK(WaitForTiles({"game://particles/fire.particle.json"}));

        // The picture of what the file holds next is there already, so the change shows it.
        constexpr std::string_view Changed = R"({"emitters": []})";
        const std::string Fire = "game://particles/fire.particle.json";
        const std::string Picture = std::format(
            "fire-{:08x}-{:016x}.png",
            core::HashString64(Fire) & 0xFFFFFFFFULL,
            core::HashString64(Changed)
        );
        const render::ImageRgba8 Image{.Width = 1, .Height = 1, .Pixels = {255, 0, 0, 255}};
        REQUIRE(render::SavePng(Pictures / Picture, Image));
        CHECK(Browser.CountShownThumbnails() == 0u);
        Write("fire.particle.json", Changed);
        CHECK(WaitFor([&] {
            return Browser.CountShownThumbnails() == 1u;
        }));
        Engine.TryGetRenderer()->GetDevice().DestroySampler(Sampler);
    }
    Engine.Shutdown();
}
#endif
