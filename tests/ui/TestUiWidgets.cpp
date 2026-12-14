// Checkbox and Slider: Buttons that hold a value. The game's value comes in through UiBind and a change goes out as
// the Button's UiAction with the new value; their styles draw the box and check mark, and the track, fill and thumb.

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
    static constexpr std::string_view ResourceName = "Settings";
    bool Vsync = false;
    f32 Volume = 50.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SettingsResource>("Settings", "Test game settings")
                .Field("Vsync", &SettingsResource::Vsync)
                .Field("Volume", &SettingsResource::Volume)
                .Build();
        return Descriptor;
    }
};

// A settings menu: a checkbox row at (100, 100) 400 x 60 and a 0..100 slider in steps of 10 at (100, 300) 400 x 60.
constexpr const char* SettingsScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"uuid": "5e000000-0000-4000-8000-000000000001", "name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px"},
      "Panel": {"style": "row"},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox"},
      "UiAction": {"name": "settings.vsync"}}},
    {"uuid": "5e000000-0000-4000-8000-000000000002", "name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Panel": {"style": "row"},
      "Button": {"style": "row"},
      "Slider": {"min": 0, "max": 100, "step": 10, "value": 50, "style": "slider"},
      "UiAction": {"name": "settings.volume"}}}
  ]
})";

// The same menu with the game's values bound in.
constexpr const char* BoundScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"uuid": "5e000000-0000-4000-8000-000000000001", "name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px"},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox"},
      "UiBind": {"bindings": [{"to": "Checkbox.checked", "from": "Settings.vsync"}]}}},
    {"uuid": "5e000000-0000-4000-8000-000000000002", "name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Button": {"style": "row"},
      "Slider": {"min": 0, "max": 100, "step": 10, "style": "slider"},
      "UiBind": {"bindings": [{"to": "Slider.value", "from": "Settings.volume"}]}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

// A screen of one entity with these components.
core::Json OneEntity(std::string_view Components) {
    return Parse(
        std::string(R"({"schema_version": 5, "screen": "one", "entities": [{"components": )") +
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

    bool Checked() {
        return Ui.GetWorld().TryGet<ui::CheckboxComponent>(Ui.GetWorld().FindEntityByName("vsync"))->Checked;
    }

    f32 Volume() {
        return Ui.GetWorld().TryGet<ui::SliderComponent>(Ui.GetWorld().FindEntityByName("volume"))->Value;
    }
};

using Actions = std::vector<ui::UiRequestedAction>;

// The default slider style's 24 px thumb travels from x 112 to 488 across the 400 px slider at x 100.
constexpr f32 TravelStartX = 112.0f;
constexpr f32 TravelPixels = 376.0f;
constexpr f32 SliderY = 330.0f;

}  // namespace

TEST_CASE("A checkbox flips on a click or confirm and asks for its action with 1 or 0", "[ui][widgets]") {
    SettingsWorld Test;
    CHECK_FALSE(Test.Checked());

    CHECK(Test.Pointer({300.0f, 130.0f}, true, true, false).Actions.empty());
    const ui::UiInputUse Clicked = Test.Pointer({300.0f, 130.0f}, false, false, true);
    CHECK(Clicked.Actions == Actions{{.Action = "settings.vsync"_id, .Input = 1.0f}});
    CHECK(Test.Checked());

    // The click focused it; confirm flips it back.
    const ui::UiInputUse Confirmed = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(Confirmed.Actions == Actions{{.Action = "settings.vsync"_id, .Input = 0.0f}});
    CHECK_FALSE(Test.Checked());
}

TEST_CASE("A slider takes the value under the pointer, follows a drag and stays on its steps", "[ui][widgets]") {
    SettingsWorld Test;
    CHECK(Test.Volume() == 50.0f);

    // A press at 78 % of the travel snaps to the nearest step, 80.
    const ui::UiInputUse Pressed = Test.Pointer({TravelStartX + (TravelPixels * 0.78f), SliderY}, true, true, false);
    CHECK(Pressed.PointerUsed);
    CHECK(Pressed.Actions == Actions{{.Action = "settings.volume"_id, .Input = 80.0f}});
    CHECK(Test.Volume() == 80.0f);

    // Dragging off the slider keeps it held: past the left end is the minimum; the same value asks for nothing.
    CHECK(Test.Pointer({0.0f, 900.0f}, false, true, false).Actions == Actions{{.Action = "settings.volume"_id}});
    CHECK(Test.Pointer({10.0f, 900.0f}, false, true, false).Actions.empty());
    CHECK(Test.Pointer({1900.0f, 900.0f}, false, true, false).Actions == Actions{{"settings.volume"_id, 100.0f}});

    // Letting go asks for nothing more, and the slider no longer follows the pointer.
    CHECK(Test.Pointer({1900.0f, 900.0f}, false, false, true).Actions.empty());
    CHECK(Test.Pointer({TravelStartX, SliderY}, false, false, false).Actions.empty());
    CHECK(Test.Volume() == 100.0f);
}

TEST_CASE("Left and right step a focused slider; up and down still move the focus", "[ui][widgets][focus]") {
    SettingsWorld Test;

    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    const world::EntityId Volume = Test.Ui.GetWorld().FindEntityByName("volume");
    (void)Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused) == Volume);

    const ui::UiInputUse Right = Test.Ui.HandleInput(ui::UiInput{.RightPressed = true});
    CHECK(Right.NavigationUsed);
    CHECK(Right.Actions == Actions{{"settings.volume"_id, 60.0f}});
    CHECK(Test.Ui.HandleInput(ui::UiInput{.LeftPressed = true}).Actions == Actions{{"settings.volume"_id, 50.0f}});
    // Confirm does nothing to a slider.
    CHECK(Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true}).Actions.empty());

    (void)Test.Ui.HandleInput(ui::UiInput{.UpPressed = true});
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
    // A game value off the slider's steps or range shows on them.
    Settings.Volume = 33.0f;
    Test.Update();
    CHECK(Test.Checked());
    CHECK(Test.Volume() == 30.0f);
    Settings.Volume = 250.0f;
    Test.Update();
    CHECK(Test.Volume() == 100.0f);

    // A game that does not take the change: the next frame shows the game's value again.
    (void)Test.Pointer({TravelStartX, SliderY}, true, true, false);
    CHECK(Test.Volume() == 0.0f);
    Test.Update();
    CHECK(Test.Volume() == 100.0f);
}

TEST_CASE("Checkbox and slider styles draw the box and check, and the track, fill and thumb", "[ui][widgets]") {
    SettingsWorld Test;
    // Row panels have no fill: the unchecked box, then the slider's track, fill and thumb.
    const core::UiDrawList& List = Test.Ui.GetDrawList();
    REQUIRE(List.Commands.size() == 4u);
    CHECK(List.Commands[0].Rect.Min == core::Vec2{100.0f, 114.0f});
    CHECK(List.Commands[0].Rect.Size == core::Vec2{32.0f, 32.0f});
    CHECK(List.Commands[1].Rect.Min == core::Vec2{100.0f, 326.0f});
    CHECK(List.Commands[1].Rect.Size == core::Vec2{400.0f, 8.0f});
    // At 50 the fill reaches the thumb's center, half way along the travel.
    CHECK(List.Commands[2].Rect.Size.x == Catch::Approx(200.0f));
    CHECK(List.Commands[3].Rect.Min.x == Catch::Approx(288.0f));
    CHECK(List.Commands[3].Rect.Size == core::Vec2{24.0f, 24.0f});

    // Clicked, the row shows its hovered fill, and the check mark draws inside the box.
    (void)Test.Pointer({300.0f, 130.0f}, true, false, true);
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
    // An empty range holds its Min.
    const ui::SliderComponent Empty{.Min = 5.0f, .Max = 5.0f, .Value = 5.0f};
    CHECK(Empty.Clamp(7.0f) == 5.0f);
    CHECK(Empty.Fraction() == 0.0f);
}

// At 3840 x 2160 the UI scale is 2. The checkbox (4 px left border) is drawn twice as big by its UiTransform; the
// 10..110 slider without steps has a 5 px border and 10 px padding at each side.
constexpr const char* ScaledScreen = R"({
  "schema_version": 5,
  "screen": "scaled",
  "input_mode": "menu",
  "entities": [
    {"uuid": "5e000000-0000-4000-8000-000000000011", "name": "vsync", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "border_left_pixels": 4},
      "UiTransform": {"scale": [2, 2]},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox", "checked": true},
      "UiAction": {"name": "settings.vsync"}}},
    {"uuid": "5e000000-0000-4000-8000-000000000012", "name": "volume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px",
               "border_left_pixels": 5, "border_right_pixels": 5, "padding_left": "10px", "padding_right": "10px"},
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
    // The 64 px box at (208, 228), inside the 8 px border, is scaled 2x about the node's center (600, 260).
    const core::UiRect& Box = List.Commands[0].Rect;
    CHECK(Near(Box.Min, core::Vec2{-184.0f, 196.0f}));
    CHECK(Near(Box.Size, core::Vec2{128.0f, 128.0f}));
    CHECK(Box.CornerRadii.x == 24.0f);
    CHECK(Box.BorderWidth == 8.0f);
    // The check mark, 14 px in, has no corner left of the box's 12 px radius.
    const core::UiRect& Check = List.Commands[1].Rect;
    CHECK(Near(Check.Min, core::Vec2{-156.0f, 224.0f}));
    CHECK(Near(Check.Size, core::Vec2{72.0f, 72.0f}));
    CHECK(Check.CornerRadii.x == 0.0f);

    // The content box runs from x 230 for 740 px; the 48 px thumb travels 692 px from x 254.
    const core::UiRect& Track = List.Commands[2].Rect;
    CHECK(Near(Track.Min, core::Vec2{230.0f, 652.0f}));
    CHECK(Near(Track.Size, core::Vec2{740.0f, 16.0f}));
    CHECK(Track.CornerRadii.x == 24.0f);
    CHECK(Near(List.Commands[3].Rect.Size, core::Vec2{370.0f, 16.0f}));
    CHECK(Near(List.Commands[4].Rect.Min, core::Vec2{576.0f, 636.0f}));
    CHECK(Near(List.Commands[4].Rect.Size, core::Vec2{48.0f, 48.0f}));

    // A quarter along the travel is a quarter along the range, off any step; a key moves a tenth of the range.
    const ui::UiInputUse Pressed = Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = {254.0f + (692.0f * 0.25f), 660.0f},
            .PointerPressed = true,
            .PointerDown = false,
            .PointerReleased = true,
        }
    );
    CHECK(Pressed.Actions == Actions{{.Action = "settings.volume"_id, .Input = 35.0f}});
    CHECK(Ui.HandleInput(ui::UiInput{.RightPressed = true}).Actions == Actions{{"settings.volume"_id, 45.0f}});

    // A slider narrower than its thumb has no travel: it holds its Min.
    Ui.GetWorld().TryGet<ui::SliderComponent>(Ui.GetWorld().FindEntityByName("volume"))->Value = 60.0f;
    Ui.GetWorld().TryGetResource<ui::UiStyles>()->SliderStyles.at("slider"_id).ThumbSizePixels = {400.0f, 24.0f};
    Update();
    const ui::UiInputUse Narrow = Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = {900.0f, 660.0f},
            .PointerPressed = true,
            .PointerDown = true,
        }
    );
    CHECK(Narrow.Actions == Actions{{.Action = "settings.volume"_id, .Input = 10.0f}});

    // A part with no height draws nothing: after the checkbox's box and check mark, only the slider's thumb draws.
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
    // One Button holds one value.
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/one.ui.json",
        OneEntity(R"({"Node": {}, "Button": {"style": "row"}, "Checkbox": {"style": "checkbox"},
                      "Slider": {"style": "slider"}})")
    ));
    // A boolean is not a slider value.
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
        return ui::UiStyles::FromJson(std::vector<core::Json>{Panels, Parse(Text)});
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
