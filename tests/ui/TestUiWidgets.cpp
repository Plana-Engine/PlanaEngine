#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/UiDrawList.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct SettingsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    bool Vsync = false;
    f32 Volume = 50.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SettingsResource>("Test game settings")
                                                           .Field("Vsync", &SettingsResource::Vsync)
                                                           .Field("Volume", &SettingsResource::Volume)
                                                           .Build();
        return Descriptor;
    }
};

constexpr const char* SettingsScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px"},
      "Panel": {},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox"},
      "UiAction": {"name": "settings.vsync"}}},
    {"name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Panel": {},
      "Button": {"style": "row"},
      "Slider": {"min": 0, "max": 100, "step": 10, "value": 50, "style": "slider"},
      "UiAction": {"name": "settings.volume"}}}
  ]
})";

constexpr const char* BoundScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px"},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox"},
      "UiBind": {"bindings": [{"to": "Checkbox.checked", "from": "Settings.vsync"}]}}},
    {"name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Button": {"style": "row"},
      "Slider": {"min": 0, "max": 100, "step": 10, "style": "slider"},
      "UiBind": {"bindings": [{"to": "Slider.value", "from": "Settings.volume"}]}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

core::Json OneEntity(std::string_view Components) {
    return Parse(
        std::string(R"({"schema_version": 5, "screen": "one", "entities": [{"name": "one", "components": )") +
        std::string(Components) + "}]}"
    );
}

struct SettingsWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    explicit SettingsWorld(std::string_view Screen = SettingsScreen) {
        Game.RegisterGameResource<SettingsResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"settings.volume"_id, "settings.vsync"_id});
        REQUIRE(Ui.LoadScreen("game://ui/settings.ui.json", Parse(Screen)));
        Update();
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputResult Pointer(core::Vec2 At, bool Pressed, bool Down, bool Released) {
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

    bool Checked() {
        return Ui.GetWorld().Get<ui::CheckboxComponent>(Ui.GetWorld().FindEntityByName("vsync")).Checked;
    }

    f32 Volume() {
        return Ui.GetWorld().Get<ui::SliderComponent>(Ui.GetWorld().FindEntityByName("volume")).Value;
    }
};

using Actions = std::vector<ui::UiRequestedAction>;

constexpr f32 TravelStartX = 112.0f;
constexpr f32 TravelPixels = 376.0f;
constexpr f32 SliderY = 330.0f;

}  // namespace

TEST_CASE("A checkbox flips on a click or confirm and asks for its action with 1 or 0", "[ui][widgets]") {
    SettingsWorld Test;
    CHECK_FALSE(Test.Checked());

    CHECK(Test.Pointer({300.0f, 130.0f}, true, true, false).Actions.empty());
    const ui::UiInputResult Clicked = Test.Pointer({300.0f, 130.0f}, false, false, true);
    CHECK(Clicked.Actions == Actions{{.Action = "settings.vsync"_id, .Value = {.Checked = true}}});
    CHECK(Test.Checked());

    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const ui::UiInputResult Confirmed = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(Confirmed.Actions == Actions{{.Action = "settings.vsync"_id, .Value = {.Checked = false}}});
    CHECK_FALSE(Test.Checked());
}

TEST_CASE("A slider takes the value under the pointer, follows a drag and stays on its steps", "[ui][widgets]") {
    SettingsWorld Test;
    CHECK(Test.Volume() == 50.0f);

    const ui::UiInputResult Pressed = Test.Pointer({TravelStartX + (TravelPixels * 0.78f), SliderY}, true, true, false);
    CHECK(Pressed.PointerUsed);
    CHECK(Pressed.Actions == Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 80.0f}}});
    CHECK(Test.Volume() == 80.0f);

    CHECK(
        Test.Pointer({0.0f, 900.0f}, false, true, false).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 0.0f}}}
    );
    CHECK(Test.Pointer({10.0f, 900.0f}, false, true, false).Actions.empty());
    CHECK(
        Test.Pointer({1900.0f, 900.0f}, false, true, false).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 100.0f}}}
    );

    CHECK(Test.Pointer({1900.0f, 900.0f}, false, false, true).Actions.empty());
    CHECK(Test.Pointer({TravelStartX, SliderY}, false, false, false).Actions.empty());
    CHECK(Test.Volume() == 100.0f);
}

TEST_CASE("A slider taken by its thumb keeps its value until the pointer moves", "[ui][widgets]") {
    SettingsWorld Test;
    REQUIRE(Test.Volume() == 50.0f);
    // Beside the middle of the thumb, where a click on the track would give the next step.
    const f32 Grip = TravelStartX + (TravelPixels * 0.5f) + 9.0f;
    CHECK(Test.Pointer({Grip, SliderY}, true, true, false).Actions.empty());
    CHECK(Test.Volume() == 50.0f);
    CHECK(Test.Pointer({Grip + (TravelPixels * 0.035f), SliderY}, false, true, false).Actions.empty());
    Test.Pointer({Grip + (TravelPixels * 0.3f), SliderY}, false, true, false);
    CHECK(Test.Volume() == 80.0f);
}

TEST_CASE("An endless slider goes on past its ends and starts from its middle", "[ui][widgets]") {
    SettingsWorld Test;
    const world::EntityId Volume = Test.Ui.GetWorld().FindEntityByName("volume");
    Test.Ui.GetWorld().Get<ui::SliderComponent>(Volume).Endless = true;
    // A press anywhere is the middle, and 200 pixels are the whole length.
    CHECK(Test.Pointer({TravelStartX, SliderY}, true, true, false).Actions.empty());
    CHECK(
        Test.Pointer({TravelStartX + 40.0f, SliderY}, false, true, false).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 70.0f}}}
    );
    CHECK(
        Test.Pointer({TravelStartX + 400.0f, SliderY}, false, true, false).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 250.0f}}}
    );
}

TEST_CASE("Left and right step a focused slider; up and down still move the focus", "[ui][widgets][focus]") {
    SettingsWorld Test;

    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    const world::EntityId Volume = Test.Ui.GetWorld().FindEntityByName("volume");
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused) == Volume);

    const ui::UiInputResult Right = Test.Ui.HandleInput(ui::UiInput{.RightPressed = true});
    CHECK(Right.NavigationUsed);
    CHECK(Right.Actions == Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 60.0f}}});
    CHECK(
        Test.Ui.HandleInput(ui::UiInput{.LeftPressed = true}).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 50.0f}}}
    );
    CHECK(Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true}).Actions.empty());

    Test.Ui.HandleInput(ui::UiInput{.UpPressed = true});
    CHECK(
        Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused) ==
        Test.Ui.GetWorld().FindEntityByName("vsync")
    );
}

TEST_CASE("Bound checkboxes and sliders show the game's values, whatever the UI asked", "[ui][widgets][bind]") {
    SettingsWorld Test(BoundScreen);
    CHECK_FALSE(Test.Checked());
    CHECK(Test.Volume() == 50.0f);

    SettingsResource& Settings = *Test.Game.TryGetResource<SettingsResource>();
    Settings.Vsync = true;
    Settings.Volume = 33.0f;
    Test.Update();
    CHECK(Test.Checked());
    CHECK(Test.Volume() == 30.0f);
    Settings.Volume = 250.0f;
    Test.Update();
    CHECK(Test.Volume() == 100.0f);

    Test.Pointer({TravelStartX, SliderY}, true, true, false);
    CHECK(Test.Volume() == 0.0f);
    Test.Update();
    CHECK(Test.Volume() == 100.0f);
}

TEST_CASE("Checkbox and slider styles draw the box and check, and the track, fill and thumb", "[ui][widgets]") {
    SettingsWorld Test;
    const core::UiDrawList& List = Test.Ui.GetDrawList();
    REQUIRE(List.Commands.size() == 4u);
    CHECK(List.Commands[0].Rect.Min == core::Vec2{100.0f, 114.0f});
    CHECK(List.Commands[0].Rect.Size == core::Vec2{32.0f, 32.0f});
    CHECK(List.Commands[1].Rect.Min == core::Vec2{100.0f, 326.0f});
    CHECK(List.Commands[1].Rect.Size == core::Vec2{400.0f, 8.0f});
    CHECK(List.Commands[2].Rect.Size.x == Catch::Approx(200.0f));
    CHECK(List.Commands[3].Rect.Min.x == Catch::Approx(288.0f));
    CHECK(List.Commands[3].Rect.Size == core::Vec2{24.0f, 24.0f});

    Test.Pointer({300.0f, 130.0f}, true, false, true);
    Test.Update();
    REQUIRE(Test.Ui.GetDrawList().Commands.size() == 6u);
    CHECK(Test.Ui.GetDrawList().Commands[0].Rect.Size == core::Vec2{400.0f, 60.0f});
    CHECK(Test.Ui.GetDrawList().Commands[2].Rect.Min == core::Vec2{107.0f, 121.0f});
    CHECK(Test.Ui.GetDrawList().Commands[2].Rect.Size == core::Vec2{18.0f, 18.0f});
}

TEST_CASE("A slider's value stays on its range and steps", "[ui][widgets]") {
    const ui::SliderComponent Stepped{.Min = 10.0f, .Max = 110.0f, .Step = 10.0f, .Value = 60.0f};
    CHECK(Stepped.Clamp(34.0f) == 30.0f);
    CHECK(Stepped.Clamp(-5.0f) == 10.0f);
    CHECK(Stepped.Clamp(500.0f) == 110.0f);
    CHECK(Stepped.Fraction() == 0.5f);
    const ui::SliderComponent Free{.Min = 10.0f, .Max = 110.0f, .Value = 10.0f};
    CHECK(Free.Clamp(33.5f) == 33.5f);
    CHECK(Free.Fraction() == 0.0f);
    const ui::SliderComponent Empty{.Min = 5.0f, .Max = 5.0f, .Value = 5.0f};
    CHECK(Empty.Clamp(7.0f) == 5.0f);
    CHECK(Empty.Fraction() == 0.0f);
}

constexpr const char* ScaledScreen = R"({
  "schema_version": 5,
  "screen": "scaled",
  "input_mode": "menu",
  "entities": [
    {"name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "border_pixels": 4},
      "UiTransform": {"scale": [2, 2]},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox", "checked": true},
      "UiAction": {"name": "settings.vsync"}}},
    {"name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px",
               "border_pixels": 5, "padding_left": "10px", "padding_right": "10px"},
      "Button": {"style": "row"},
      "Slider": {"min": 10, "max": 110, "value": 60, "style": "slider"},
      "UiAction": {"name": "settings.volume"}}}
  ]
})";

bool Near(core::Vec2 Left, core::Vec2 Right) {
    return glm::all(glm::lessThan(glm::abs(Left - Right), core::Vec2(0.01f)));
}

TEST_CASE("Widget parts follow the UI scale, the node's border, padding and UiTransform", "[ui][widgets]") {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    Ui.SetActionNames({"settings.volume"_id, "settings.vsync"_id});
    REQUIRE(Ui.LoadScreen("game://ui/scaled.ui.json", Parse(ScaledScreen)));
    const auto Update = [&] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 3840, .DisplayHeightPixels = 2160}
        ));
    };
    Update();
    const core::UiDrawList& List = Ui.GetDrawList();
    REQUIRE(List.Commands.size() == 5u);
    const core::UiRect& Box = List.Commands[0].Rect;
    CHECK(Near(Box.Min, core::Vec2{-184.0f, 196.0f}));
    CHECK(Near(Box.Size, core::Vec2{128.0f, 128.0f}));
    CHECK(Box.CornerRadii.x == 24.0f);
    CHECK(Box.BorderWidth == 8.0f);
    const core::UiRect& Check = List.Commands[1].Rect;
    CHECK(Near(Check.Min, core::Vec2{-156.0f, 224.0f}));
    CHECK(Near(Check.Size, core::Vec2{72.0f, 72.0f}));
    CHECK(Check.CornerRadii.x == 0.0f);

    const core::UiRect& Track = List.Commands[2].Rect;
    CHECK(Near(Track.Min, core::Vec2{230.0f, 652.0f}));
    CHECK(Near(Track.Size, core::Vec2{740.0f, 16.0f}));
    CHECK(Track.CornerRadii.x == 24.0f);
    CHECK(Near(List.Commands[3].Rect.Size, core::Vec2{370.0f, 16.0f}));
    CHECK(Near(List.Commands[4].Rect.Min, core::Vec2{576.0f, 636.0f}));
    CHECK(Near(List.Commands[4].Rect.Size, core::Vec2{48.0f, 48.0f}));

    const ui::UiInputResult Pressed = Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = {254.0f + (692.0f * 0.25f), 660.0f},
            .PointerPressed = true,
            .PointerDown = false,
            .PointerReleased = true,
        }
    );
    CHECK(Pressed.Actions == Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 35.0f}}});
    Ui.HandleInput(ui::UiInput{.DownPressed = true});
    Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(
        Ui.HandleInput(ui::UiInput{.RightPressed = true}).Actions ==
        Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 45.0f}}}
    );

    Ui.GetWorld().Get<ui::SliderComponent>(Ui.GetWorld().FindEntityByName("volume")).Value = 60.0f;
    Ui.GetWorld().TryGetResource<ui::UiStyles>()->SliderStyles.at("slider"_id).ThumbSizePixels = {400.0f, 24.0f};
    Update();
    const ui::UiInputResult Narrow = Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = {900.0f, 660.0f},
            .PointerPressed = true,
            .PointerDown = true,
        }
    );
    CHECK(Narrow.Actions == Actions{{.Action = "settings.volume"_id, .Value = {.Slider = 10.0f}}});

    Ui.GetWorld().TryGetResource<ui::UiStyles>()->SliderStyles.at("slider"_id).TrackThicknessPixels = 0.0f;
    Update();
    REQUIRE(Ui.GetDrawList().Commands.size() == 3u);
    CHECK(Near(Ui.GetDrawList().Commands[2].Rect.Size, core::Vec2{800.0f, 48.0f}));
}

TEST_CASE("Checkboxes and sliders load only with a button, their style and a range", "[ui][widgets]") {
    SettingsWorld Test;
    CHECK(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Checkbox": {"style": "checkbox"}})")
    ));
    CHECK_FALSE(
        Test.Ui.LoadScreen("game://ui/one.ui.json", OneEntity(R"({"Node": {}, "Checkbox": {"style": "checkbox"}})"))
    );
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Checkbox": {"style": "slider"}})")
    ));
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Slider": {"min": 5, "max": 5, "style": "slider"}})")
    ));
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Checkbox": {"style": "checkbox"},
                      "Slider": {"style": "slider"}})")
    ));
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Slider": {"style": "slider"},
                      "UiBind": {"bindings": [{"to": "Slider.value", "from": "Settings.vsync"}]}})")
    ));
}

TEST_CASE("Checkbox and slider styles name panel styles that exist", "[ui][widgets][style]") {
    const auto Read = [](std::string_view Text) {
        const core::Json Panels = Parse(R"({"palette": {"white": [1, 1, 1, 1]},
                                             "panel_styles": {"box": {"background_color": "white"}}})");
        return test::ReadUiStyles(std::vector<core::Json>{Panels, Parse(Text)});
    };
    const core::Result<ui::UiStyles> Good = Read(R"({
      "checkbox_styles": {"check": {"box": "box", "check": "box", "box_size_pixels": 40}},
      "slider_styles": {"bar": {"track": "box", "fill": "box", "thumb": "box", "thumb_size_pixels": [10, 30]}}})");
    REQUIRE(Good);
    CHECK(Good->FindCheckbox("check"_id)->BoxSizePixels == 40.0f);
    CHECK(Good->FindSlider("bar"_id)->ThumbSizePixels == core::Vec2{10.0f, 30.0f});

    CHECK_FALSE(Read(R"({"checkbox_styles": {"check": {"box": "box", "check": "missing"}}})"));
    CHECK_FALSE(Read(R"({"slider_styles": {"bar": {"track": "box", "fill": "box"}}})"));
    CHECK_FALSE(Read(R"({"slider_styles": {"bar": {"track": "box", "fill": "box", "thumb": "box",
                                                   "track_thickness_pixels": -1}}})"));
}

TEST_CASE("Scroll bar styles name panel styles that exist", "[ui][widgets][style][scroll_bar]") {
    const auto Read = [](std::string_view Text) {
        const core::Json Panels = Parse(R"({"palette": {"white": [1, 1, 1, 1]},
                                             "panel_styles": {"box": {"background_color": "white"}}})");
        return test::ReadUiStyles(std::vector<core::Json>{Panels, Parse(Text)});
    };
    const core::Result<ui::UiStyles> Good = Read(R"({"scroll_bar_styles": {"bar": {
      "track": "box", "thumb": "box", "thumb_dragged": "box", "width_pixels": 12, "min_thumb_pixels": 40}}})");
    REQUIRE(Good);
    CHECK(Good->FindScrollBar("bar"_id)->WidthPixels == 12.0f);
    CHECK(Good->FindScrollBar("bar"_id)->MinThumbPixels == 40.0f);
    CHECK(Good->FindScrollBar("missing"_id) == nullptr);

    CHECK_FALSE(Read(R"({"scroll_bar_styles": {"bar": {"track": "box", "thumb": "box"}}})"));
    CHECK_FALSE(
        Read(R"({"scroll_bar_styles": {"bar": {"track": "box", "thumb": "box", "thumb_dragged": "missing"}}})")
    );
    CHECK_FALSE(Read(R"({"scroll_bar_styles": {"bar": {"track": "box", "thumb": "box", "thumb_dragged": "box",
                                                       "width_pixels": -1}}})"));
}
