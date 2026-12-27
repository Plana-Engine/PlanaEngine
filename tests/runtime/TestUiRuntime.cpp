#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/GameProjectConfig.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/SceneSerializer.h"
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

constexpr const char* Menu = R"({
  "SchemaVersion": 5,
  "Screen": "menu",
  "InputMode": "menu",
  "CancelAction": "menu.resume",
  "Entities": [
    {"Name": "resume", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "100px"},
      "Panel": {},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "menu.resume"}}},
    {"Name": "resume_label", "Components": {
      "Node": {},
      "Text": {"Key": "menu.resume"},
      "ChildOf": {"Parent": "resume"}}},
    {"Name": "quit", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "300px", "Width": "400px", "Height": "100px"},
      "Panel": {},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "menu.quit"}}},
    {"Name": "locked", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "500px", "Width": "400px", "Height": "100px"},
      "Panel": {},
      "Button": {"Style": "button", "Disabled": true},
      "UiAction": {"Name": "menu.quit"}}}
  ]
})";

core::Json Parse(const char* Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

// The same buttons over a running game, where input beside them stays the game's.
core::Json ButtonsOverGame() {
    core::Json Screen = Parse(Menu);
    Screen.Erase("InputMode");
    Screen.Erase("CancelAction");
    return Screen;
}

struct MenuLogResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 Resumed = 0;
    u32 Quit = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<MenuLogResource>("Test game resource: menu actions heard.")
                .Field("Resumed", &MenuLogResource::Resumed)
                .Field("Quit", &MenuLogResource::Quit)
                .Build();
        return Descriptor;
    }
};

using MenuGameWorld = gameplay::GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<MenuLogResource>>;

void HearMenu(MenuGameWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        MenuLogResource& Log = World.GetResource<MenuLogResource>();
        Log.Resumed += Message.Action == "menu.resume"_id ? 1u : 0u;
        Log.Quit += Message.Action == "menu.quit"_id ? 1u : 0u;
    }
}

class MenuGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "menu_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<MenuLogResource>();
        Components.RegisterUiAction("menu.resume");
        Components.RegisterUiAction("menu.quit");
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "menu_game.hear", .Stage = world::SystemStage::PrePhysics}, HearMenu);
    }
};

struct ScreenFlowResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    bool Opened = false;
    u32 Resumed = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ScreenFlowResource>("Test game resource: the menu it opened and closed.")
                .Field("Opened", &ScreenFlowResource::Opened)
                .Field("Resumed", &ScreenFlowResource::Resumed)
                .Build();
        return Descriptor;
    }
};

using ScreenGameWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<ScreenFlowResource>,
    world::Sends<gameplay::OpenScreenRequest, gameplay::CloseScreenRequest>>;

constexpr std::string_view MenuPath = "engine://ui/menu.ui.json";

void RunScreenFlow(ScreenGameWorld& World) {
    ScreenFlowResource& Flow = World.GetResource<ScreenFlowResource>();
    if (!Flow.Opened) {
        Flow.Opened = true;
        World.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath(MenuPath)});
        World.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath("engine://ui/missing.ui.json")});
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == "menu.resume"_id) {
            ++Flow.Resumed;
            World.SendRequest(gameplay::CloseScreenRequest{.Path = core::UiScreenPath(MenuPath)});
        }
    }
}

class ScreenGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "screen_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<ScreenFlowResource>();
        Components.RegisterUiAction("menu.resume");
        Components.RegisterUiAction("menu.quit");
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "screen_game.flow", .Stage = world::SystemStage::PrePhysics}, RunScreenFlow);
    }
};

platform::InputFrame Tap(platform::KeyCode Key, core::Vec2 PointerPixels = {0.0f, 0.0f}) {
    platform::InputFrame Frame{};
    Frame.PointerPosition = PointerPixels;
    Frame.RecordKeyEvent(Key, true);
    Frame.RecordKeyEvent(Key, false);
    return Frame;
}

constexpr core::Vec2 OnResume{300.0f, 150.0f};
constexpr core::Vec2 OnQuit{300.0f, 350.0f};
constexpr core::Vec2 OnLocked{300.0f, 550.0f};
constexpr core::Vec2 OnNothing{1500.0f, 900.0f};

}  // namespace

TEST_CASE("A runtime without graphics lays out its screens and takes their input", "[ui][runtime]") {
    const test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-ui-headless")));
    CHECK_FALSE(Engine.IsGraphicsActive());
    ui::UiWorld* const Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    const core::Result<core::Json> Screen = core::Json::Parse(
        R"({"SchemaVersion": 5, "Screen": "headless_box", "Entities": [
            {"Name": "Box", "Components": {"Node": {"Width": "200px", "Height": "100px"}}}]})"
    );
    REQUIRE(Screen);
    REQUIRE(Ui->LoadScreen("engine://ui/headless_box.ui.json", *Screen));
    REQUIRE(Engine.StepFrame());
    CHECK(test::ValueOf(Ui->FindNodeRect("Box")).SizePixels.x > 0.0f);
    CHECK(Engine.Inspect().Contains("Ui"));
    Engine.Shutdown();
}

TEST_CASE("The runtime gives the UI the input first and the game the pressed buttons' actions", "[ui][button]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-ui-button");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );

    MenuGameModule Module;
    // 1920 x 1080 shows the menu at its reference size, so its pixels are the file's.
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-button", "", 1920, 1080);
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI button runtime test");
    }
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/menu.ui.json", Menu));
    REQUIRE(Engine.LoadUiScreen("engine://ui/menu.ui.json"));
    REQUIRE(Engine.StepFrame());
    std::filesystem::create_directories(Content.Path / "audio", Ignored);
    for (const char* File : {"blip.soundcue.json", "blip.wav"}) {
        REQUIRE(
            std::filesystem::copy_file(
                test::GetContentDirectory() / "audio" / File,
                Content.Path / "audio" / File,
                Ignored
            )
        );
    }
    Engine.TryGetUi()->GetWorld().TryGetResource<ui::UiStyles>()->ButtonStyles.at("button"_id).ClickSound =
        core::SoundCuePath("engine://audio/blip.soundcue.json");
    const auto Log = [&Engine]() -> const MenuLogResource& {
        return *std::as_const(Engine.GetWorld()).TryGetResource<MenuLogResource>();
    };

    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::MouseLeft, OnResume));
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Log().Resumed == 1u);
    const core::Json Streams = Engine.GetAudioEngine().Inspect()["Streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[usize{0}]["Pan"].AsF32() == 0.0f);

    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::Down));
    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::Down));
    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::Enter));
    REQUIRE(Engine.StepFrames(4) == 4);
    CHECK(Log().Quit == 1u);
    CHECK(Log().Resumed == 1u);

    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::Escape));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Log().Resumed == 2u);

    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::MouseLeft, OnNothing));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Log().Resumed == 2u);
    CHECK(Log().Quit == 1u);

    // A press the UI used is not the game's while held or let go either; one beside the UI is.
    Engine.TryGetUi()->ClearScreens();
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/hud.ui.json", core::ToCanonicalJsonText(ButtonsOverGame())));
    REQUIRE(Engine.LoadUiScreen("engine://ui/hud.ui.json"));
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.PatchTuning(
        "input_bindings",
        core::Json{{"Contexts", {{"Default", {{"Actions", {{"fire", {"MouseLeft"}}}}}}}}}
    ));
    const auto Fire = [&Engine](core::Vec2 At, bool Down) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
        const platform::ResolvedInputActions& Seen =
            std::as_const(Engine.GetWorld()).TryGetResource<gameplay::PlayerInputs>()->Slots[0];
        return std::pair{Seen.IsActionDown("fire"_id), Seen.WasActionReleased("fire"_id)};
    };
    CHECK(Fire(OnQuit, true) == std::pair{false, false});
    CHECK(Fire(OnNothing, true) == std::pair{false, false});
    CHECK(Fire(OnNothing, false) == std::pair{false, false});
    CHECK(Fire(OnNothing, true) == std::pair{true, false});
    CHECK(Fire(OnNothing, false) == std::pair{false, true});
    Engine.Shutdown();
}

TEST_CASE("The game opens a menu screen with a request and closes it when the menu is cancelled", "[ui][screen]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-ui-screen-flow");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );

    ScreenGameModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-screen-flow", "", 1920, 1080);
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI screen request runtime test");
    }
    REQUIRE(Engine.GetVfs().WriteTextAtomic(MenuPath, Menu));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{std::string(MenuPath)});

    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::Escape));
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(std::as_const(Engine.GetWorld()).TryGetResource<ScreenFlowResource>()->Resumed == 1u);
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    Engine.Shutdown();
}

TEST_CASE("A replay presses the recorded buttons and starts with the screens open then", "[ui][button][replay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-ui-button-replay");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );

    MenuGameModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-button-replay", "", 1920, 1080);
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI button replay test");
    }
    const std::string ScenePath = "engine://scenes/empty.scene.json";
    REQUIRE(Engine.GetVfs()
                .WriteTextAtomic(ScenePath, core::ToCanonicalJsonText(world::SceneSerializer::ToJson(world::World{}))));
    REQUIRE(Engine.LoadScene(ScenePath));
    REQUIRE(Engine.GetVfs().WriteTextAtomic(MenuPath, Menu));
    REQUIRE(Engine.LoadUiScreen(MenuPath));
    REQUIRE(Engine.StepFrame());
    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::MouseLeft, OnResume));
    REQUIRE(Engine.StepFrames(4) == 4);
    const auto Log = [&Engine]() -> const MenuLogResource& {
        return *std::as_const(Engine.GetWorld()).TryGetResource<MenuLogResource>();
    };
    REQUIRE(Log().Resumed == 1u);
    const core::Result<core::Json> Recording = Engine.BuildReplay();
    REQUIRE(Recording);

    Engine.TryGetUi()->ClearScreens();
    REQUIRE(Engine.StartReplay(*Recording));
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{std::string(MenuPath)});
    // A click during the replay is not part of it.
    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::MouseLeft, OnQuit));
    for (u32 Frame = 0; Frame < 100 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.InspectReplay()["Result"]["Matches"] == true);
    CHECK(Log().Resumed == 1u);
    CHECK(Log().Quit == 0u);
    Engine.Shutdown();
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

TEST_CASE("The engine's default project languages are its own content language", "[ui][locale]") {
    const runtime::GameProjectConfig Project{};
    CHECK(Project.DefaultLanguage == ui::EngineContentLanguage);
    REQUIRE(Project.Languages.size() == 1u);
    CHECK(Project.Languages.front() == ui::EngineContentLanguage);
}

TEST_CASE("The runtime starts the UI in a project language, never one the game lacks", "[ui][locale][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-languages", "", 64, 64);
    Config.UiLanguage = "fr";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI start language check");
    }
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    const auto* Locale = Ui->GetWorld().TryGetResource<ui::UiLocale>();
    REQUIRE(Locale != nullptr);
    CHECK(Locale->Language == Config.Project.DefaultLanguage);
    CHECK(Locale->DefaultLanguage == Config.Project.DefaultLanguage);
    Engine.Shutdown();
}
