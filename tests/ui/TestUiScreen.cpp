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
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PauseMenu = R"({
  "SchemaVersion": 5,
  "Screen": "pause_menu",
  "Entities": [
    {"Name": "root", "Components": {
      "Node": {"Width": "100%", "Height": "100%", "FlexDirection": "Column"}}},
    {"Name": "title", "Components": {
      "Node": {"Height": "120px"},
      "Panel": {"Style": "panel"},
      "ChildOf": {"Parent": "root"}}},
    {"Name": "body", "Components": {
      "Node": {"FlexGrowFactor": 1.0},
      "Panel": {"Style": "button"},
      "Visibility": {"Value": "Visible"},
      "ChildOf": {"Parent": "root"}}}
  ]
})";

core::Json ParseScreen(const char* Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

struct ScreenTestWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    ScreenTestWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }
};

constexpr std::string_view TitleName = "title";
constexpr std::string_view BodyName = "body";

struct PurposeListResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<std::string> Items{"one"};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PurposeListResource>("List source for UI purpose checks.")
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
    const world::EntityId TitleEntity = Test.Find(TitleName);
    REQUIRE(TitleEntity.IsValid());
    CHECK(Test.Ui.GetWorld().GetUuid(TitleEntity) == core::Uuid::FromName("game://ui/pause_menu.ui.json#title"));
    Test.Update();
    const auto* Title = Test.Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(TitleEntity);
    REQUIRE(Title != nullptr);
    CHECK(Title->SizePixels.x == 1920.0f);
    CHECK(Title->SizePixels.y == 120.0f);
    CHECK(Test.Ui.GetDrawList().Commands.size() == 2u);
}

TEST_CASE("A broken screen file is refused and the loaded screen stays", "[ui][screen]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ScreenTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    const world::EntityId Title = Test.Find(TitleName);

    const char* Broken = GENERATE(
        R"([1, 2])",
        R"({"SchemaVersion": 5, "Entities": []})",
        R"({"SchemaVersion": 5, "Screen": "a", "SceneName": "a", "Entities": []})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Node": {}, "Mesh": {}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Node": {"Colour": 1}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Panel": {"Style": "panel"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Node": {}, "BackgroundColor": {}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Node": {}, "Panel": {"Style": "x"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Name": "a", "Components": {"Node": {}, "Text": {"Key": "a"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [
            {"Name": "a", "Components": {"Node": {}, "Button": {"Style": "button"}, "Panel": {"Style": "panel"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [{"Components": {"Node": {}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [
            {"Name": "twin", "Components": {"Node": {}}},
            {"Name": "twin", "Components": {"Node": {}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [
            {"Name": "a", "Components": {"Node": {}, "ChildOf": {"Parent": "missing"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [
            {"Name": "a", "Components": {"Node": {}, "ChildOf": {"Parent": "a"}}}]})",
        R"({"SchemaVersion": 5, "Screen": "a", "Entities": [
            {"Uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "Components": {"Node": {}}},
            {"Uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "Components": {"Node": {}}}]})",
        R"({"SchemaVersion": 4, "Screen": "a", "Entities": []})"
    );
    INFO(Broken);
    const char* Path = GENERATE("game://ui/other.ui.json", "game://ui/pause_menu.ui.json");
    const core::Result<void> Loaded = Test.Ui.LoadScreen(Path, ParseScreen(Broken));
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Message.find(Path) != std::string::npos);
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{"game://ui/pause_menu.ui.json"});
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == 3u);
    CHECK(Test.Find(TitleName) == Title);
}

TEST_CASE(
    "Reloading the loaded screen keeps its named entities even when reordered and applies changes",
    "[ui][screen]"
) {
    ScreenTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    Test.Update();
    const world::EntityId Title = Test.Find(TitleName);

    constexpr const char* Edited = R"({
      "SchemaVersion": 5,
      "Screen": "pause_menu",
      "Entities": [
        {"Name": "footer", "Components": {
          "Node": {"Height": "80px"},
          "Panel": {"Style": "panel"},
          "ChildOf": {"Parent": "root"}}},
        {"Name": "root", "Components": {
          "Node": {"Width": "100%", "Height": "100%", "FlexDirection": "Column"}}},
        {"Name": "title", "Components": {
          "Node": {"Height": "200px"},
          "Panel": {"Style": "button_pressed"},
          "ChildOf": {"Parent": "root"}}}
      ]
    })";
    REQUIRE(Test.Ui.LoadScreen("game://ui/pause_menu.ui.json", ParseScreen(Edited)));
    Test.Update();
    CHECK(Test.Find(TitleName) == Title);
    CHECK_FALSE(Test.Find(BodyName).IsValid());
    CHECK(Test.Find("footer").IsValid());
    CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);
    CHECK(Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Title).SizePixels.y == 200.0f);
    CHECK(Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.Find("footer")).PositionPixels.y == 0.0f);
    CHECK(Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Title).PositionPixels.y == 80.0f);

    constexpr const char* Other =
        R"({"SchemaVersion": 5, "Screen": "hud", "Entities": [{"Name": "root", "Components": {"Node": {}}}]})";
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", ParseScreen(Other)));
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == 1u);
    CHECK_FALSE(Test.Find("title").IsValid());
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
    const core::Uuid TitleId = core::Uuid::FromName("engine://ui/pause_menu.ui.json#title");
    const world::EntityId Title = Ui.GetWorld().FindEntityByUuid(TitleId);
    REQUIRE(Title.IsValid());

    std::string Red = PauseMenu;
    Red.replace(Red.find(R"("Style": "panel")"), 16, R"("Style": "button_pressed")");
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/pause_menu.ui.json", Red));
    REQUIRE(Engine.StepFrame());
    CHECK(Ui.GetWorld().FindEntityByUuid(TitleId) == Title);
    CHECK(Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);

    std::string Broken = Red;
    Broken.replace(Broken.find(R"("Node": {"Height")"), 6, R"("Mesh")");
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/pause_menu.ui.json", Broken));
    REQUIRE(Engine.StepFrame());
    CHECK(Ui.GetWorld().GetAliveEntityCount() == 3u);
    CHECK(Ui.GetWorld().Get<ui::PanelComponent>(Title).Style == "button_pressed"_id);

    const auto PanelColor = [&Ui] {
        return Ui.GetWorld().TryGetResource<ui::UiStyles>()->FindPanel("panel"_id)->BackgroundColor;
    };
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://ui/default_styles.json",
        R"({"Palette": {"red": [1, 0, 0, 1]}, "PanelStyles": {"panel": {"BackgroundColor": "red"},
            "button": {"BackgroundColor": "red"}, "button_pressed": {"BackgroundColor": "red"}}})"
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(PanelColor() == core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://ui/default_styles.json",
        R"({"Palette": {"blue": [0, 0, 1, 1]}, "PanelStyles": {"panel": {"BackgroundColor": "blue"}}})"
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
    CHECK(RuntimeUi.Ui.Inspect()["Purpose"] == "runtime");
    RuntimeUi.Ui.ClearScreens();
    CHECK(RuntimeUi.Ui.GetOpenScreens().empty());
    CHECK_FALSE(RuntimeUi.Ui.OpenScreen("engine://editor/ui/shell.ui.json", ParseScreen(PauseMenu)));
    constexpr const char* EditorRowList = R"({
      "SchemaVersion": 5,
      "Screen": "bad_list",
      "Entities": [
        {"Uuid": "6f6b0c64-0000-4000-8000-000000000010", "Name": "rows", "Components": {
          "Node": {"Width": "100%", "Height": "100%"},
          "UiList": {"From": "PurposeList.Items", "Template": "engine://editor/ui/entity_row.ui.json"}}}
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
    CHECK(EditorUi.Inspect()["Purpose"] == "editor");
    CHECK_FALSE(EditorUi.OpenScreen("game://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    CHECK_FALSE(EditorUi.OpenScreen("engine://ui/pause_menu.ui.json", ParseScreen(PauseMenu)));
    constexpr const char* RuntimeRowList = R"({
      "SchemaVersion": 5,
      "Screen": "bad_editor_list",
      "Entities": [
        {"Uuid": "6f6b0c64-0000-4000-8000-000000000011", "Name": "rows", "Components": {
          "Node": {"Width": "100%", "Height": "100%"},
          "UiList": {"From": "PurposeList.Items", "Template": "game://ui/row.ui.json"}}}
      ]
    })";
    CHECK_FALSE(EditorUi.OpenScreen("engine://editor/ui/list.ui.json", ParseScreen(RuntimeRowList)));
    REQUIRE(EditorUi.OpenScreen("engine://editor/ui/panel.ui.json", ParseScreen(PauseMenu)));
    CHECK(EditorUi.GetOpenScreens() == std::vector<std::string>{"engine://editor/ui/panel.ui.json"});
}
