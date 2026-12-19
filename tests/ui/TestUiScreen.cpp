#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PauseMenu = R"({
  "schema_version": 5,
  "screen": "pause_menu",
  "entities": [
    {"uuid": "6f6b0c64-0000-4000-8000-000000000001", "name": "root", "components": {
      "Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
    {"uuid": "6f6b0c64-0000-4000-8000-000000000002", "name": "title", "components": {
      "Node": {"height": "120px"},
      "Panel": {"style": "panel"},
      "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-000000000001"}}},
    {"uuid": "6f6b0c64-0000-4000-8000-000000000003", "name": "body", "components": {
      "Node": {"flex_grow_factor": 1.0},
      "Panel": {"style": "button"},
      "Visibility": {"value": "Visible"},
      "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-000000000001"}}}
  ]
})";

core::Json ParseScreen(const char* Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

struct ScreenTestWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    ScreenTestWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
    }

    world::EntityId Find(const char* Uuid) {
        core::Uuid Id{};
        REQUIRE(core::Uuid::TryParse(Uuid, Id));
        return Ui.GetWorld().FindEntityByUuid(Id);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }
};

constexpr const char* TitleUuid = "6f6b0c64-0000-4000-8000-000000000002";
constexpr const char* BodyUuid = "6f6b0c64-0000-4000-8000-000000000003";

struct PurposeListResource {
    static constexpr std::string_view ResourceName = "PurposeList";
    std::vector<std::string> Items{"one"};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PurposeListResource>("PurposeList", "List source for UI purpose checks.")
                .Field("Items", &PurposeListResource::Items)
                .Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("A screen file loads its UI entities with the scene loader", "[ui][screen]") {
    ScreenTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{"game://ui/pause_menu.ui.json"});
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == 3u);
    CHECK(Test.Ui.GetWorld().GetSceneName() == "pause_menu");
    Test.Update();
    const auto* Title = Test.Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Test.Find(TitleUuid));
    REQUIRE(Title != nullptr);
    CHECK(Title->SizePixels.x == 1920.0f);
    CHECK(Title->SizePixels.y == 120.0f);
    CHECK(Test.Ui.GetDrawList().Commands.size() == 2u);
}

TEST_CASE("A broken screen file is refused and the loaded screen stays", "[ui][screen]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ScreenTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    const world::EntityId Title = Test.Find(TitleUuid);

    const char* Broken = GENERATE(
        R"([1, 2])",
        R"({"schema_version": 5, "entities": []})",
        R"({"schema_version": 5, "screen": "a", "scene_name": "a", "entities": []})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Node": {}, "Mesh": {}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Node": {"colour": 1}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Panel": {"style": "panel"}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Node": {}, "BackgroundColor": {}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Node": {}, "Panel": {"style": "x"}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [{"components": {"Node": {}, "Text": {"key": "a"}}}]})",
        R"({"schema_version": 5, "screen": "a", "entities": [
            {"uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "components": {"Node": {}}},
            {"uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "components": {"Node": {}}}]})",
        R"({"schema_version": 4, "screen": "a", "entities": []})"
    );
    INFO(Broken);
    const char* Path = GENERATE("game://ui/other.ui.json", "game://ui/pause_menu.ui.json");
    const core::Result<void> Loaded = Test.Ui.LoadScreen(Path, ParseScreen(Broken));
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Message.find(Path) != std::string::npos);
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{"game://ui/pause_menu.ui.json"});
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == 3u);
    CHECK(Test.Find(TitleUuid) == Title);
}

TEST_CASE("Reloading the loaded screen keeps its entities and applies the changes", "[ui][screen]") {
    ScreenTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    Test.Update();
    const world::EntityId Title = Test.Find(TitleUuid);

    constexpr const char* Edited = R"({
      "schema_version": 5,
      "screen": "pause_menu",
      "entities": [
        {"uuid": "6f6b0c64-0000-4000-8000-000000000001", "name": "root", "components": {
          "Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
        {"uuid": "6f6b0c64-0000-4000-8000-000000000002", "name": "title", "components": {
          "Node": {"height": "200px"},
          "Panel": {"style": "button_pressed"},
          "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-000000000001"}}},
        {"uuid": "6f6b0c64-0000-4000-8000-000000000004", "name": "footer", "components": {
          "Node": {"height": "80px"},
          "Panel": {"style": "panel"},
          "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-000000000001"}}}
      ]
    })";
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(Edited)));
    Test.Update();
    CHECK(Test.Find(TitleUuid) == Title);
    CHECK_FALSE(Test.Find(BodyUuid).IsValid());
    CHECK(Test.Find("6f6b0c64-0000-4000-8000-000000000004").IsValid());
    CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);
    CHECK(Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Title).SizePixels.y == 200.0f);

    constexpr const char* Other =
        R"({"schema_version": 5, "screen": "hud", "entities": [{"components": {"Node": {}}}]})";
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", ParseScreen(Other)));
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == 1u);
    CHECK_FALSE(Test.Find(TitleUuid).IsValid());
}

TEST_CASE(
    "The runtime reloads its UI screen when the file changes and keeps it when the change is broken",
    "[ui][screen][hotreload]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-ui-screen");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );

    {
        std::ofstream Screen(Content.Path / "ui" / "pause_menu.ui.json", std::ios::binary);
        Screen << PauseMenu;
    }

    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-screen", "", 320, 180);
    Config.ContentRootDirectory = Content.Path.generic_string();
    Config.EnableHotReload = true;
    Config.InitialUiScreenPath = "engine://ui/pause_menu.ui.json";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI screen hot reload test");
    }
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"engine://ui/pause_menu.ui.json"});
    CHECK_FALSE(Engine.LoadUiScreen("engine://ui/missing.ui.json"));
    ui::UiWorld& Ui = *Engine.TryGetUi();
    core::Uuid TitleId{};
    REQUIRE(core::Uuid::TryParse(TitleUuid, TitleId));
    const world::EntityId Title = Ui.GetWorld().FindEntityByUuid(TitleId);
    REQUIRE(Title.IsValid());

    std::string Red = PauseMenu;
    Red.replace(Red.find(R"("style": "panel")"), 16, R"("style": "button_pressed")");
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/pause_menu.ui.json", Red));
    REQUIRE(Engine.StepFrame());
    CHECK(Ui.GetWorld().FindEntityByUuid(TitleId) == Title);
    CHECK(Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);

    std::string Broken = Red;
    Broken.replace(Broken.find(R"("Node": {"height")"), 6, R"("Mesh")");
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/pause_menu.ui.json", Broken));
    REQUIRE(Engine.StepFrame());
    CHECK(Ui.GetWorld().GetAliveEntityCount() == 3u);
    CHECK(Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);

    const auto PanelColor = [&Ui] {
        return Ui.GetWorld().TryGetResource<ui::UiStyles>()->FindPanel("panel"_id)->BackgroundColor;
    };
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://ui/default_styles.json",
        R"({"palette": {"red": [1, 0, 0, 1]}, "panel_styles": {"panel": {"background_color": "red"},
            "button": {"background_color": "red"}, "button_pressed": {"background_color": "red"}}})"
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(PanelColor() == core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://ui/default_styles.json",
        R"({"palette": {"blue": [0, 0, 1, 1]}, "panel_styles": {"panel": {"background_color": "blue"}}})"
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(PanelColor() == core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});

    Engine.Shutdown();
}

TEST_CASE("A UI screen given at start that does not load stops the start", "[ui][screen]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-ui-screen-missing");
    Config.InitialUiScreenPath = "engine://ui/missing.ui.json";
    runtime::Runtime Engine;
    const core::Result<void> Started = Engine.Initialize(Config);
    REQUIRE_FALSE(Started);
    CHECK(Started.error().Message.find("missing.ui.json") != std::string::npos);
    CHECK_FALSE(Engine.IsInitialized());
}

TEST_CASE("Runtime and Editor UiWorlds share the same screen loader and refuse each other's paths", "[ui][screen]") {
    world::World Game;
    Game.RegisterGameResource<PurposeListResource>();

    ScreenTestWorld RuntimeUi;
    RuntimeUi.Ui.SetGameWorld(&Game);
    CHECK(RuntimeUi.Ui.GetPurpose() == ui::UiPurpose::Runtime);
    CHECK(RuntimeUi.Ui.Inspect()["purpose"] == "runtime");
    RuntimeUi.Ui.ClearScreens();
    CHECK(RuntimeUi.Ui.GetOpenScreens().empty());
    CHECK_FALSE(RuntimeUi.Ui.OpenScreen("engine://ui/editor/shell.ui.json", ParseScreen(PauseMenu)));
    constexpr const char* EditorRowList = R"({
      "schema_version": 5,
      "screen": "bad_list",
      "entities": [
        {"uuid": "6f6b0c64-0000-4000-8000-000000000010", "name": "rows", "components": {
          "Node": {"width": "100%", "height": "100%"},
          "UiList": {"from": "PurposeList.items", "template": "engine://ui/editor/entity_row.ui.json"}}}
      ]
    })";
    CHECK_FALSE(RuntimeUi.Ui.OpenScreen("game://ui/bad_list.ui.json", ParseScreen(EditorRowList)));
    REQUIRE(RuntimeUi.Ui.OpenScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    RuntimeUi.Update();
    CHECK_FALSE(RuntimeUi.Ui.GetDrawList().IsEmpty());

    RuntimeUi.Ui.ClearScreens();
    CHECK(RuntimeUi.Ui.GetOpenScreens().empty());
    CHECK(RuntimeUi.Ui.GetWorld().GetAliveEntityCount() == 0u);
    CHECK(RuntimeUi.Ui.GetDrawList().IsEmpty());

    ui::UiWorld EditorUi(
        ui::UiWorldConfig{
            .Purpose = ui::UiPurpose::Editor,
            .ReadFile = test::MakeContentFileReader(),
        }
    );
    REQUIRE(ui::RegisterUi(EditorUi));
    REQUIRE(EditorUi.LoadStyles());
    EditorUi.SetGameWorld(&Game);
    CHECK(EditorUi.GetPurpose() == ui::UiPurpose::Editor);
    CHECK(EditorUi.Inspect()["purpose"] == "editor");
    CHECK_FALSE(EditorUi.OpenScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    CHECK_FALSE(EditorUi.OpenScreen("engine://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    constexpr const char* RuntimeRowList = R"({
      "schema_version": 5,
      "screen": "bad_editor_list",
      "entities": [
        {"uuid": "6f6b0c64-0000-4000-8000-000000000011", "name": "rows", "components": {
          "Node": {"width": "100%", "height": "100%"},
          "UiList": {"from": "PurposeList.items", "template": "game://ui/row.ui.json"}}}
      ]
    })";
    CHECK_FALSE(EditorUi.OpenScreen("engine://ui/editor/list.ui.json", ParseScreen(RuntimeRowList)));
    REQUIRE(EditorUi.OpenScreen("engine://ui/editor/panel.ui.json", ParseScreen(PauseMenu)));
    CHECK(EditorUi.GetOpenScreens() == std::vector<std::string>{"engine://ui/editor/panel.ui.json"});
}
