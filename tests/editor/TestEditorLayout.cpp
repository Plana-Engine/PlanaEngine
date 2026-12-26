#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "EditorLayout.h"
#include "PrefabYard.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "YardShell.h"
#include "plana/core/Math.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

TEST_CASE("The Editor's layout file keeps everything and a broken one starts afresh", "[editor][preferences]") {
    const test::ScopedTemporaryDirectory Folder("plana-editor-layout-file");
    const std::filesystem::path File = Folder.Path / "editor_layout.json";
    CHECK(editor::ReadEditorLayout(File) == editor::EditorLayout{});

    editor::EditorLayout Layout{
        .PanelSizes = {{"right", 512.5f}},
        .SelectedTabs = {{"tools", "output_log"}},
        .BottomPanelShown = false,
        .EngineContentShown = true,
        .FlippedSections = {"Transform"},
        .Window = platform::WindowPlacement{.X = -40, .Y = 20, .Width = 1200, .Height = 800, .Maximized = true},
    };
    Layout.AddRecentScene("pong", "game://scenes/a.scene.json");
    Layout.AddRecentScene("pong", "game://scenes/b.scene.json");
    Layout.AddRecentScene("pong", "game://scenes/a.scene.json");
    CHECK(
        Layout.RecentScenes.at("pong") ==
        std::vector<std::string>{"game://scenes/a.scene.json", "game://scenes/b.scene.json"}
    );
    REQUIRE(editor::WriteEditorLayout(File, Layout));
    CHECK(editor::ReadEditorLayout(File) == Layout);

    std::ofstream(File, std::ios::binary) << "{ broken";
    CHECK(editor::ReadEditorLayout(File) == editor::EditorLayout{});
}

TEST_CASE("The Editor opens again with the panel sizes and tabs it closed with", "[editor][preferences][gpu]") {
    const test::ScopedTemporaryDirectory Folder("plana-editor-layout");
    const std::string Preferences = platform::PathToUtf8(Folder.Path / "editor_preferences.json");
    f32 Width = 0.0f;
    {
        test::YardShell Shell(test::PrefabYard::MakeYard(), nullptr, Preferences);
        if (!Shell.Started) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor layout test");
        }
        const f32 Before = test::ValueOf(Shell.Session.FindShellNode("right")).SizePixels.x;
        const core::Vec2 Splitter = Shell.MiddleOf("split_right");
        Shell.Drag(Splitter, Splitter - core::Vec2(90.0f, 0.0f));
        Shell.Click(Shell.MiddleOf("tab_output_log"));
        Width = test::ValueOf(Shell.Session.FindShellNode("right")).SizePixels.x;
        CHECK(Width > Before + 60.0f);
        CHECK(Shell.Session.FindShellNode("page_output_log").has_value());
    }
    test::YardShell Shell(test::PrefabYard::MakeYard(), nullptr, Preferences);
    REQUIRE(Shell.Started);
    CHECK(test::ValueOf(Shell.Session.FindShellNode("right")).SizePixels.x == Width);
    CHECK(Shell.Session.FindShellNode("page_output_log").has_value());
}

TEST_CASE("Panels made too large for the window leave room for the 3D view", "[editor][gpu]") {
    const test::ScopedTemporaryDirectory Folder("plana-editor-layout-large");
    REQUIRE(
        editor::WriteEditorLayout(
            Folder.Path / "editor_layout.json",
            editor::EditorLayout{.PanelSizes = {{"right", 3000.0f}, {"bottom", 3000.0f}}}
        )
    );
    test::YardShell Shell(
        test::PrefabYard::MakeYard(),
        nullptr,
        platform::PathToUtf8(Folder.Path / "editor_preferences.json")
    );
    if (!Shell.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor layout test");
    }
    const ui::UiNodeRect View = test::ValueOf(Shell.Session.FindShellNode("viewport_image"));
    CHECK(View.SizePixels.x >= 200.0f);
    CHECK(View.SizePixels.y >= 60.0f);
    const ui::UiNodeRect Right = test::ValueOf(Shell.Session.FindShellNode("right"));
    CHECK(Right.MinPixels.x + Right.SizePixels.x <= 1280.5f);
}
#endif
