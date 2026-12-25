#include <catch2/catch_test_macros.hpp>
#include <filesystem>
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
#include "plana/audio/AudioEngine.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Menu = R"({
  "schema_version": 5,
  "screen": "menu",
  "input_mode": "menu",
  "cancel_action": "menu.resume",
  "entities": [
    {"name": "resume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "menu.resume"}}},
    {"name": "resume_label", "components": {
      "Node": {},
      "Text": {"key": "menu.resume"},
      "ChildOf": {"parent": "resume"}}},
    {"name": "quit", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "menu.quit"}}},
    {"name": "locked", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "500px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button", "disabled": true},
      "UiAction": {"name": "menu.quit"}}}
  ]
})";

core::Json Parse(const char* Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

// The same buttons over a running game, where input beside them stays the game's.
core::Json ButtonsOverGame() {
    core::Json Screen = Parse(Menu);
    Screen.Erase("input_mode");
    Screen.Erase("cancel_action");
    return Screen;
}

struct MenuWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    MenuWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetActionNames({"menu.resume"_id, "menu.quit"_id});
        REQUIRE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
        Update();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    ui::UiInteraction InteractionOf(std::string_view Name) {
        return Ui.GetWorld().Get<ui::InteractionRuntimeComponent>(Find(Name)).Value;
    }

    core::StringId PanelStyleOf(std::string_view Name) {
        return Ui.GetWorld().Get<ui::PanelComponent>(Find(Name)).Style;
    }

    world::EntityId Focused() {
        return Ui.GetWorld().Resolve(Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputUse Pointer(core::Vec2 At, bool Pressed, bool Down, bool Released) {
        return Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = Pressed,
                .PointerDown = Down,
                .PointerReleased = Released,
            }
        );
    }
};

struct MenuLogResource {
    static constexpr std::string_view ResourceName = "MenuLog";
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
    static constexpr std::string_view ResourceName = "ScreenFlow";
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

TEST_CASE("A screen loads only the UI actions the game handles and the button styles that exist", "[ui][button]") {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    CHECK_FALSE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
    Ui.SetActionNames({"menu.resume"_id});
    CHECK_FALSE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
    Ui.SetActionNames({"menu.quit"_id, "menu.resume"_id});
    CHECK(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));

    constexpr const char* UnknownStyle = R"({"schema_version": 5, "screen": "menu", "entities": [
      {"name": "a", "components": {"Node": {}, "Button": {"style": "no_such_style"}}}]})";
    CHECK_FALSE(Ui.LoadScreen("game://ui/other.ui.json", Parse(UnknownStyle)));
}

TEST_CASE("A click is a press and a release on the same button, and it asks for the button's action", "[ui][button]") {
    MenuWorld Test;
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::None);

    const ui::UiInputUse Hover = Test.Pointer(OnResume, false, false, false);
    CHECK_FALSE(Hover.PointerUsed);
    CHECK(Hover.PointerOverUi);
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Hovered);
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_hovered"_id);
    CHECK(Test.PanelStyleOf("quit") == "button"_id);

    const ui::UiInputUse Press = Test.Pointer(OnResume, true, true, false);
    CHECK(Press.PointerUsed);
    CHECK(Press.Actions.empty());
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Pressed);
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_pressed"_id);

    const ui::UiInputUse Release = Test.Pointer(OnResume, false, false, true);
    CHECK(Release.PointerUsed);
    CHECK(Release.Actions == std::vector<ui::UiRequestedAction>{{"menu.resume"_id}});
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Hovered);
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Pointer(OnNothing, false, false, false);
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button"_id);

    CHECK(Release.Sounds.empty());

    const core::SoundCuePath Click("engine://audio/blip.soundcue.json");
    Test.Ui.GetWorld().TryGetResource<ui::UiStyles>()->ButtonStyles.at("button"_id).ClickSound = Click;
    const ui::UiInputUse Tap = Test.Pointer(OnQuit, true, false, true);
    CHECK(Tap.PointerUsed);
    CHECK(Tap.Actions == std::vector<ui::UiRequestedAction>{{"menu.quit"_id}});
    CHECK(Tap.Sounds == std::vector<core::SoundCuePath>{Click});

    CHECK(Test.Pointer(OnResume, true, true, false).PointerUsed);
    const ui::UiInputUse Moved = Test.Pointer(OnQuit, false, false, true);
    CHECK(Moved.PointerUsed);
    CHECK(Moved.Actions.empty());
    CHECK(Moved.Sounds.empty());

    CHECK_FALSE(Test.Pointer(OnNothing, true, true, false).PointerUsed);
    CHECK_FALSE(Test.Pointer(OnNothing, false, false, true).PointerUsed);

    CHECK(Test.Pointer(OnLocked, true, true, false).PointerUsed);
    CHECK(Test.InteractionOf("locked") == ui::UiInteraction::None);
    CHECK(Test.Pointer(OnLocked, false, false, true).Actions.empty());
    Test.Update();
    CHECK(Test.PanelStyleOf("locked") == "button_disabled"_id);
}

TEST_CASE("The pointer is over the UI on a button and anywhere under a menu", "[ui][button]") {
    MenuWorld Test;
    CHECK(Test.Pointer(OnNothing, false, false, false).PointerOverUi);
    Test.Ui.ClearScreens();
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", ButtonsOverGame()));
    Test.Update();
    CHECK(Test.Pointer(OnResume, false, false, false).PointerOverUi);
    CHECK_FALSE(Test.Pointer(OnNothing, false, false, false).PointerOverUi);
}

TEST_CASE("An open menu always shows a focused button while a gamepad is in use", "[ui][button][focus]") {
    MenuWorld Test;
    const ui::UiInputUse Opened = Test.Ui.HandleInput(ui::UiInput{.GamepadInUse = true});
    CHECK_FALSE(Opened.NavigationUsed);
    CHECK(Test.Focused() == Test.Find("resume"));

    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true, .GamepadInUse = true});
    CHECK(Test.Focused() == Test.Find("quit"));
    Test.Ui.HandleInput(ui::UiInput{.GamepadInUse = true});
    CHECK(Test.Focused() == Test.Find("quit"));

    const ui::UiInputUse Confirm = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true, .GamepadInUse = true});
    CHECK(Confirm.Actions == std::vector<ui::UiRequestedAction>{{"menu.quit"_id}});
}

TEST_CASE(
    "Navigation moves the input focus between buttons and confirm presses the focused one",
    "[ui][button][focus]"
) {
    MenuWorld Test;
    CHECK_FALSE(Test.Focused().IsValid());

    const ui::UiInputUse Unfocused = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK_FALSE(Unfocused.NavigationUsed);
    CHECK(Unfocused.AllInputUsed);
    CHECK(Unfocused.Actions.empty());

    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    CHECK(Test.Focused() == Test.Find("resume"));
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_hovered"_id);

    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("quit"));
    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    CHECK(Test.Focused() == Test.Find("quit"));

    const ui::UiInputUse Confirm = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(Confirm.NavigationUsed);
    CHECK(Confirm.Actions == std::vector<ui::UiRequestedAction>{{"menu.quit"_id}});

    Test.Ui.HandleInput(ui::UiInput{.UpPressed = true});
    CHECK(Test.Focused() == Test.Find("resume"));

    Test.Pointer(OnNothing, false, false, false);
    CHECK(Test.Focused() == Test.Find("resume"));
    Test.Pointer(OnQuit, false, false, false);
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button"_id);
    CHECK(Test.PanelStyleOf("quit") == "button_hovered"_id);

    Test.Ui.HandleInput(ui::UiInput{.UpPressed = true});
    CHECK(Test.Focused() == Test.Find("resume"));
    Test.Pointer(OnQuit, true, true, false);
    CHECK_FALSE(Test.Focused().IsValid());

    CHECK(
        Test.Ui.HandleInput(ui::UiInput{.CancelPressed = true}).Actions ==
        std::vector<ui::UiRequestedAction>{{"menu.resume"_id}}
    );
}

TEST_CASE("A button's text children show its look's text style", "[ui][button]") {
    MenuWorld Test;
    auto& Styles = *Test.Ui.GetWorld().TryGetResource<ui::UiStyles>();
    ui::UiButtonStyle Style = *Styles.FindButton("button"_id);
    Style.States[static_cast<usize>(ui::UiButtonState::Hovered)].Text = "title"_id;
    Styles.ButtonStyles.insert_or_assign("button"_id, Style);

    Test.Update();
    const world::EntityId Label = Test.Find("resume_label");
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Label).Style == "button"_id);
    Test.Pointer(OnResume, false, false, false);
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Label).Style == "title"_id);
}

TEST_CASE("A button's text that names a style of its own keeps it", "[ui][button]") {
    MenuWorld Test;
    const world::EntityId Label = Test.Find("resume_label");
    Test.Ui.GetWorld().Get<ui::TextComponent>(Label).Style = "title"_id;
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Label).Style == "title"_id);
    Test.Pointer(OnResume, false, false, false);
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Label).Style == "title"_id);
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
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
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
    const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[usize{0}]["pan"].AsF32() == 0.0f);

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
        core::Json{{"contexts", {{"Default", {{"actions", {{"fire", {"MouseLeft"}}}}}}}}}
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
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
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
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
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
    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);

    Engine.TryGetUi()->ClearScreens();
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{std::string(MenuPath)});
    // A click during the replay is not part of it.
    Engine.GetPlatform().InjectInput(Tap(platform::KeyCode::MouseLeft, OnQuit));
    for (u32 Frame = 0; Frame < 100 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    CHECK(Log().Resumed == 1u);
    CHECK(Log().Quit == 0u);
    Engine.Shutdown();
}

TEST_CASE("Of two overlapping nodes without a parent, the later one in the reloaded file is on top", "[ui][screen]") {
    MenuWorld Test;
    core::Json Overlapping = Parse(Menu);
    core::Json& Entities = Overlapping["entities"];
    Entities[2]["components"]["Node"] = Entities[0]["components"]["Node"];
    REQUIRE(Test.Ui.LoadScreen("game://ui/menu.ui.json", Overlapping));
    Test.Update();
    const auto Click = [&Test] {
        return Test.Pointer(core::Vec2{200.0f, 150.0f}, true, false, true).Actions;
    };
    CHECK(Click() == std::vector<ui::UiRequestedAction>{{"menu.quit"_id}});

    std::swap(Entities[0], Entities[2]);
    REQUIRE(Test.Ui.ReloadScreen("game://ui/menu.ui.json", Overlapping));
    Test.Update();
    CHECK(Click() == std::vector<ui::UiRequestedAction>{{"menu.resume"_id}});
}
