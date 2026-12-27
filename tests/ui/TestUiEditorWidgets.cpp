// Widgets an editor screen is built from: Menu (menu bar, submenus), Tooltip, Tabs, Splitter, TextureNode, DrawingNode
// and drag and drop (DragSource onto DropTarget).

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/UiDrawList.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* EditorScreen = R"({
  "SchemaVersion": 5,
  "Screen": "editor",
  "Entities": [
    {"Name": "bar", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "0px", "Width": "600px", "Height": "40px"}}},
    {"Name": "scene_menu", "Components": {
      "Node": {"Width": "100px", "Height": "40px"}, "Panel": {}, "Button": {"Style": "button"},
      "Menu": {}, "ChildOf": {"Parent": "bar"}}},
    {"Name": "scene_popup", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "100%", "Width": "200px",
               "FlexDirection": "Column"},
      "Panel": {"Style": "panel"}, "Popup": {}, "GlobalZIndex": {"Value": 1},
      "ChildOf": {"Parent": "scene_menu"}}},
    {"Name": "save", "Components": {
      "Node": {"Height": "40px"}, "Button": {"Style": "row"}, "UiAction": {"Name": "editor.save"},
      "ChildOf": {"Parent": "scene_popup"}}},
    {"Name": "recent", "Components": {
      "Node": {"Height": "40px"}, "Button": {"Style": "row"}, "Menu": {},
      "ChildOf": {"Parent": "scene_popup"}}},
    {"Name": "recent_popup", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100%", "Top": "0px", "Width": "200px",
               "FlexDirection": "Column"},
      "Panel": {"Style": "panel"}, "Popup": {}, "GlobalZIndex": {"Value": 2},
      "ChildOf": {"Parent": "recent"}}},
    {"Name": "open_a", "Components": {
      "Node": {"Height": "40px"}, "Button": {"Style": "row"}, "UiAction": {"Name": "editor.open_a"},
      "ChildOf": {"Parent": "recent_popup"}}},
    {"Name": "view_menu", "Components": {
      "Node": {"Width": "100px", "Height": "40px"}, "Panel": {}, "Button": {"Style": "button"},
      "Menu": {}, "ChildOf": {"Parent": "bar"}}},
    {"Name": "view_popup", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "100%", "Width": "200px",
               "FlexDirection": "Column"},
      "Panel": {"Style": "panel"}, "Popup": {}, "GlobalZIndex": {"Value": 1},
      "ChildOf": {"Parent": "view_menu"}}},
    {"Name": "grid", "Components": {
      "Node": {"Height": "40px"}, "Button": {"Style": "row"}, "UiAction": {"Name": "editor.grid"},
      "ChildOf": {"Parent": "view_popup"}}},
    {"Name": "snap_item", "Components": {
      "Node": {"Height": "40px"}, "ChildOf": {"Parent": "view_popup"}}},
    {"Name": "snap", "Components": {
      "Node": {"Height": "40px", "Width": "100%"}, "Button": {"Style": "row"}, "UiAction": {"Name": "editor.snap"},
      "ChildOf": {"Parent": "snap_item"}}},

    {"Name": "play", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "1500px", "Top": "0px", "Width": "100px", "Height": "40px"},
      "Panel": {}, "Button": {"Style": "button"}, "UiAction": {"Name": "editor.play"}}},
    {"Name": "play_tip", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "100%", "Width": "200px", "Height": "40px"},
      "Panel": {"Style": "panel"}, "Tooltip": {"DelaySec": 0}, "GlobalZIndex": {"Value": 1},
      "ChildOf": {"Parent": "play"}}},

    {"Name": "tabs", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "200px", "Width": "400px", "Height": "300px",
               "FlexDirection": "Column"},
      "Tabs": {"Selected": "hierarchy"}}},
    {"Name": "tab_row", "Components": {
      "Node": {"Height": "40px"}, "ChildOf": {"Parent": "tabs"}}},
    {"Name": "tab_hierarchy", "Components": {
      "Node": {"Width": "100px"}, "Panel": {}, "Button": {"Style": "button"},
      "TabButton": {"Page": "hierarchy"}, "ChildOf": {"Parent": "tab_row"}}},
    {"Name": "tab_inspector", "Components": {
      "Node": {"Width": "100px"}, "Panel": {}, "Button": {"Style": "button"},
      "TabButton": {"Page": "inspector"}, "UiAction": {"Name": "editor.tab"},
      "ChildOf": {"Parent": "tab_row"}}},
    {"Name": "page_hierarchy", "Components": {
      "Node": {"FlexGrowFactor": 1}, "TabPage": {"Name": "hierarchy"},
      "ChildOf": {"Parent": "tabs"}}},
    {"Name": "page_inspector", "Components": {
      "Node": {"FlexGrowFactor": 1}, "TabPage": {"Name": "inspector"},
      "ChildOf": {"Parent": "tabs"}}},

    {"Name": "panes", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "600px", "Width": "1000px", "Height": "200px"}}},
    {"Name": "left_pane", "Components": {
      "Node": {"Width": "300px"}, "ChildOf": {"Parent": "panes"}}},
    {"Name": "left_splitter", "Components": {
      "Node": {"Width": "8px"}, "Panel": {}, "Button": {"Style": "button"},
      "Splitter": {"Target": "left_pane", "MinPixels": 64},
      "ChildOf": {"Parent": "panes"}}},
    {"Name": "middle_pane", "Components": {
      "Node": {"FlexGrowFactor": 1}, "ChildOf": {"Parent": "panes"}}},
    {"Name": "right_splitter", "Components": {
      "Node": {"Width": "8px"}, "Panel": {}, "Button": {"Style": "button"},
      "Splitter": {"Target": "right_pane"},
      "ChildOf": {"Parent": "panes"}}},
    {"Name": "right_pane", "Components": {
      "Node": {"Width": "200px"}, "ChildOf": {"Parent": "panes"}}},

    {"Name": "view", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "1200px", "Top": "600px", "Width": "320px", "Height": "180px"},
      "TextureNode": {"Texture": "viewport"}, "DropTarget": {"Action": "editor.drop"}}},
    {"Name": "graph", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "1600px", "Top": "600px", "Width": "100px", "Height": "40px"},
      "DrawingNode": {"Drawing": "graph"}}},
    {"Name": "asset", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "1200px", "Top": "100px", "Width": "200px", "Height": "40px"},
      "Panel": {}, "Button": {"Style": "button"}, "UiAction": {"Name": "editor.pick"},
      "DragSource": {"Payload": "engine://prefabs/crate.prefab.json"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

core::Json Edited(std::string_view Old, std::string_view New) {
    std::string Text(EditorScreen);
    const usize At = Text.find(Old);
    REQUIRE(At != std::string::npos);
    Text.replace(At, Old.size(), New);
    return Parse(Text);
}

constexpr std::string_view ScreenPath = "engine://ui/editor_test.ui.json";

struct EditorScreenWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    EditorScreenWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetActionNames(
            {"editor.save"_id,
             "editor.open_a"_id,
             "editor.grid"_id,
             "editor.snap"_id,
             "editor.play"_id,
             "editor.tab"_id,
             "editor.drop"_id,
             "editor.pick"_id}
        );
        REQUIRE(Ui.LoadScreen(ScreenPath, Parse(EditorScreen)));
        Update();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputResult Click(core::Vec2 At) {
        ui::UiInputResult Use = Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = true,
                .PointerDown = false,
                .PointerReleased = true,
            }
        );
        Update();
        return Use;
    }

    ui::UiInputResult Point(core::Vec2 At, bool Down = false) {
        ui::UiInputResult Use =
            Ui.HandleInput(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerDown = Down});
        Update();
        return Use;
    }

    ui::UiInputResult Press(core::Vec2 At) {
        ui::UiInputResult Use = Ui.HandleInput(
            ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerPressed = true, .PointerDown = true}
        );
        Update();
        return Use;
    }

    ui::UiInputResult Release(core::Vec2 At) {
        ui::UiInputResult Use =
            Ui.HandleInput(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerReleased = true});
        Update();
        return Use;
    }

    // Keys pressed while the pointer rests at At.
    ui::UiInputResult Keys(core::Vec2 At, ui::UiInput Pressed) {
        Pressed.PointerPresent = true;
        Pressed.PointerPixels = At;
        ui::UiInputResult Use = Ui.HandleInput(Pressed);
        Update();
        return Use;
    }

    bool Open(std::string_view Menu) {
        return Ui.GetWorld().Get<ui::MenuRuntimeComponent>(Find(Menu)).Open;
    }

    const ui::NodeRuntimeComponent& Placed(std::string_view Name) {
        return Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Find(Name));
    }

    ui::UiInteraction Interaction(std::string_view Name) {
        return Ui.GetWorld().Get<ui::InteractionRuntimeComponent>(Find(Name)).Value;
    }

    core::StringId PanelStyle(std::string_view Name) {
        return Ui.GetWorld().Get<ui::PanelComponent>(Find(Name)).Style;
    }
};

using Actions = std::vector<ui::UiRequestedAction>;

constexpr core::Vec2 OnSceneMenu{50.0f, 20.0f};
constexpr core::Vec2 OnViewMenu{150.0f, 20.0f};
constexpr core::Vec2 OnSave{100.0f, 60.0f};
constexpr core::Vec2 OnRecent{100.0f, 100.0f};
constexpr core::Vec2 OnOpenA{300.0f, 100.0f};
constexpr core::Vec2 OnNothing{1000.0f, 500.0f};

}  // namespace

TEST_CASE("A menu bar opens a menu on click and another on pointing at it", "[ui][menu]") {
    EditorScreenWorld Test;
    CHECK_FALSE(Test.Placed("scene_popup").Shown);

    CHECK(Test.Click(OnSceneMenu).Actions.empty());
    CHECK(Test.Open("scene_menu"));
    CHECK(Test.Placed("scene_popup").Shown);
    CHECK(Test.Placed("save").PositionPixels == core::Vec2{0.0f, 40.0f});
    CHECK(Test.PanelStyle("scene_menu") == "button_pressed"_id);

    Test.Point(OnViewMenu);
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK(Test.Open("view_menu"));
    CHECK(Test.Placed("view_popup").Shown);
    CHECK_FALSE(Test.Placed("scene_popup").Shown);
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
    CHECK(Test.PanelStyle("view_menu") == "button_pressed"_id);

    Test.Point(OnSceneMenu);
    CHECK(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("view_menu"));
    CHECK(Test.PanelStyle("scene_menu") == "button_pressed"_id);
    CHECK(Test.PanelStyle("view_menu") == "button"_id);

    CHECK(Test.Click(OnSceneMenu).Actions.empty());
    CHECK_FALSE(Test.Open("scene_menu"));
    Test.Point(OnNothing);
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
    Test.Point(OnViewMenu);
    CHECK_FALSE(Test.Open("view_menu"));
}

TEST_CASE("A menu item asks for its action and closes every open menu", "[ui][menu]") {
    EditorScreenWorld Test;
    Test.Click(OnSceneMenu);
    CHECK(Test.Click(OnSave).Actions == Actions{{.Action = "editor.save"_id}});
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Placed("scene_popup").Shown);

    Test.Click(OnSceneMenu);
    const ui::UiInputResult Outside = Test.Click(OnNothing);
    CHECK(Outside.PointerUsed);
    CHECK(Outside.Actions.empty());
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
}

TEST_CASE("A menu item wrapped in a row node (a list item) asks for its action too", "[ui][menu]") {
    EditorScreenWorld Test;
    Test.Click(OnViewMenu);
    CHECK(Test.Click(core::Vec2{150.0f, 100.0f}).Actions == Actions{{.Action = "editor.snap"_id}});
    CHECK_FALSE(Test.Open("view_menu"));
}

TEST_CASE("A submenu opens when pointed at and closes when another item is", "[ui][menu]") {
    EditorScreenWorld Test;
    Test.Click(OnSceneMenu);
    Test.Point(OnRecent);
    CHECK(Test.Open("scene_menu"));
    CHECK(Test.Open("recent"));
    CHECK(Test.Placed("open_a").PositionPixels == core::Vec2{200.0f, 80.0f});
    CHECK(Test.Placed("open_a").StackIndex > Test.Placed("save").StackIndex);

    Test.Point(OnSave);
    CHECK(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("recent"));

    Test.Point(OnRecent);
    Test.Click(OnRecent);
    CHECK(Test.Open("scene_menu"));
    CHECK(Test.Open("recent"));
    Test.Point(OnOpenA);
    CHECK(Test.Open("recent"));
    CHECK(Test.Click(OnOpenA).Actions == Actions{{.Action = "editor.open_a"_id}});
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("recent"));
}

TEST_CASE("Keys pick a row of an open menu and Cancel closes it, on a screen that is no menu", "[ui][menu][focus]") {
    EditorScreenWorld Test;
    CHECK_FALSE(Test.Keys(OnSceneMenu, {.CancelPressed = true}).NavigationUsed);
    Test.Click(OnSceneMenu);

    SECTION("Cancel closes the innermost menu, also under a resting pointer") {
        Test.Point(OnRecent);
        REQUIRE(Test.Open("recent"));
        CHECK(Test.Keys(OnRecent, {.CancelPressed = true}).NavigationUsed);
        CHECK_FALSE(Test.Open("recent"));
        CHECK(Test.Open("scene_menu"));
        Test.Keys(OnRecent, {});
        CHECK_FALSE(Test.Open("recent"));
        Test.Keys(OnRecent, {.CancelPressed = true});
        CHECK_FALSE(Test.Open("scene_menu"));
        CHECK(Test.Click(OnNothing).Actions.empty());
    }

    SECTION("the arrows start at the first row and Confirm runs one") {
        Test.Keys(OnSceneMenu, {.DownPressed = true});
        CHECK(Test.Keys(OnSceneMenu, {.ConfirmPressed = true}).Actions == Actions{{.Action = "editor.save"_id}});
        CHECK_FALSE(Test.Open("scene_menu"));
        CHECK(Test.Keys(OnSceneMenu, {.ConfirmPressed = true}).Actions.empty());
        CHECK_FALSE(Test.Open("scene_menu"));
    }
}

TEST_CASE("A tooltip shows only while the pointer is on its button", "[ui][tooltip]") {
    EditorScreenWorld Test;
    CHECK_FALSE(Test.Placed("play_tip").Shown);
    Test.Point({1550.0f, 20.0f});
    CHECK(Test.Interaction("play") == ui::UiInteraction::Hovered);
    CHECK(Test.Placed("play_tip").Shown);
    CHECK(Test.Placed("play_tip").PositionPixels == core::Vec2{1500.0f, 40.0f});

    // On a button at the display's right edge (1920 px) the 200 px tooltip moves left to stay readable.
    Test.Ui.GetWorld().Get<ui::NodeComponent>(Test.Find("play")).Left = ui::UiLength::Px(1820.0f);
    Test.Update();
    Test.Point({1870.0f, 20.0f});
    CHECK(Test.Placed("play_tip").Shown);
    CHECK(Test.Placed("play_tip").PositionPixels == core::Vec2{1720.0f, 40.0f});

    Test.Point(OnNothing);
    CHECK_FALSE(Test.Placed("play_tip").Shown);
}

TEST_CASE("A tooltip waits for the pointer to rest, and a disabled button has one too", "[ui][tooltip]") {
    constexpr core::Vec2 OnPlay{1550.0f, 20.0f};
    EditorScreenWorld Test;
    Test.Ui.GetWorld().Get<ui::TooltipComponent>(Test.Find("play_tip")).DelaySec = 0.4f;
    Test.Ui.GetWorld().Get<ui::ButtonComponent>(Test.Find("play")).Disabled = true;
    Test.Point(OnPlay);
    CHECK_FALSE(Test.Placed("play_tip").Shown);
    for (i32 Frame = 0; Frame < 30; ++Frame) {
        Test.Point(OnPlay);
    }
    CHECK(Test.Interaction("play") == ui::UiInteraction::None);
    CHECK(Test.Placed("play_tip").Shown);
    Test.Point(OnNothing);
    Test.Point(OnPlay);
    CHECK_FALSE(Test.Placed("play_tip").Shown);
}

TEST_CASE(
    "A menu row is picked in one press, drag and release, and a menu closes behind another window",
    "[ui][menu]"
) {
    EditorScreenWorld Test;
    Test.Press(OnSceneMenu);
    CHECK(Test.Open("scene_menu"));
    Test.Point(OnSave, /*Down=*/true);
    CHECK(Test.Release(OnSave).Actions == Actions{{.Action = "editor.save"_id}});
    CHECK_FALSE(Test.Open("scene_menu"));

    Test.Press(OnSceneMenu);
    CHECK(Test.Release(OnSceneMenu).Actions.empty());
    CHECK(Test.Open("scene_menu"));
    Test.Keys(OnNothing, {.FocusLost = true});
    CHECK_FALSE(Test.Open("scene_menu"));
}

TEST_CASE("Tabs show the selected page, which takes the room of the others", "[ui][tabs]") {
    EditorScreenWorld Test;
    CHECK(Test.Placed("page_hierarchy").Shown);
    CHECK(Test.Placed("page_hierarchy").SizePixels == core::Vec2{400.0f, 260.0f});
    CHECK_FALSE(Test.Placed("page_inspector").Shown);
    CHECK(Test.PanelStyle("tab_hierarchy") == "button_pressed"_id);
    CHECK(Test.PanelStyle("tab_inspector") == "button"_id);

    Test.Click({50.0f, 220.0f});
    const ui::UiInputResult Chosen = Test.Click({150.0f, 220.0f});
    CHECK(Chosen.Actions == Actions{{.Action = "editor.tab"_id, .Text = "inspector"}});
    CHECK(Test.Ui.GetWorld().Get<ui::TabsComponent>(Test.Find("tabs")).Selected == "inspector"_id);
    CHECK_FALSE(Test.Placed("page_hierarchy").Shown);
    CHECK(Test.Placed("page_inspector").Shown);
    CHECK(Test.Placed("page_inspector").PositionPixels == core::Vec2{0.0f, 240.0f});
    Test.Point(OnNothing);
    CHECK(Test.PanelStyle("tab_hierarchy") == "button"_id);
    CHECK(Test.PanelStyle("tab_inspector") == "button_pressed"_id);

    Test.Ui.GetWorld().Get<ui::TabsComponent>(Test.Find("tabs")).Selected = "hierarchy"_id;
    Test.Update();
    CHECK(Test.PanelStyle("tab_hierarchy") == "button_pressed"_id);
    CHECK(Test.PanelStyle("tab_inspector") == "button"_id);
}

TEST_CASE("Dragging a splitter resizes its target, kept at least its smallest size", "[ui][splitter]") {
    EditorScreenWorld Test;
    REQUIRE(Test.Placed("left_pane").SizePixels.x == 300.0f);

    Test.Press({304.0f, 700.0f});
    Test.Point({404.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 400.0f);
    CHECK(Test.Placed("left_splitter").PositionPixels.x == 400.0f);
    Test.Point({0.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 64.0f);
    CHECK(Test.Release({0.0f, 700.0f}).Actions.empty());
    Test.Point({300.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 64.0f);

    REQUIRE(Test.Placed("right_pane").SizePixels.x == 200.0f);
    const f32 Grip = Test.Placed("right_splitter").PositionPixels.x + 4.0f;
    Test.Press({Grip, 700.0f});
    Test.Point({Grip - 50.0f, 700.0f}, true);
    Test.Release({Grip - 50.0f, 700.0f});
    CHECK(Test.Placed("right_pane").SizePixels.x == 250.0f);
}

TEST_CASE("A splitter leaves room for what is on its other side", "[ui][splitter]") {
    EditorScreenWorld Test;
    Test.Press({304.0f, 700.0f});
    Test.Point({5000.0f, 700.0f}, true);
    const f32 Widest = Test.Placed("left_pane").SizePixels.x;
    CHECK(Widest > 300.0f);
    CHECK(Test.Placed("right_splitter").PositionPixels.x - Test.Placed("left_splitter").PositionPixels.x >= 160.0f);
    Test.Release({5000.0f, 700.0f});
}

TEST_CASE("A texture node draws the texture its program names", "[ui][texture]") {
    EditorScreenWorld Test;
    const auto Draws = [&](u32 Texture) {
        return std::ranges::any_of(Test.Ui.GetDrawList().Commands, [&](const core::UiDrawCommand& Command) {
            return Command.BindlessTextureIndex == Texture;
        });
    };
    CHECK_FALSE(Draws(7u));

    Test.Ui.SetTexture("viewport"_id, ui::UiImageInfo{.BindlessTextureIndex = 7u, .SizePixels = {320.0f, 180.0f}});
    Test.Update();
    CHECK(Draws(7u));

    const ui::UiNodeRect View = Test.Ui.FindNodeRect("view").value_or(ui::UiNodeRect{});
    CHECK(View.MinPixels == core::Vec2{1200.0f, 600.0f});
    CHECK(View.SizePixels == core::Vec2{320.0f, 180.0f});
    CHECK_FALSE(Test.Ui.FindNodeRect("page_inspector").has_value());
    CHECK_FALSE(Test.Ui.FindNodeRect("no_such_node").has_value());
}

TEST_CASE("A drawing node stretches the shapes its program draws over itself", "[ui][drawing]") {
    EditorScreenWorld Test;
    constexpr u32 Red = 0xFF0000FFu;
    const auto ListRed = [&] {
        std::vector<core::Vec2> Points;
        for (const core::UiVertex& Vertex : Test.Ui.GetDrawList().Vertices) {
            if (Vertex.ColorRgba8 == Red) {
                Points.push_back(Vertex.Position);
            }
        }
        return Points;
    };
    CHECK(ListRed().empty());

    Test.Ui.SetDrawing(
        "graph"_id,
        ui::UiDrawing{
            .SizePixels = {2.0f, 1.0f},
            .Vertices =
                {{.Position = {0.0f, 0.0f}, .ColorRgba8 = Red},
                 {.Position = {1.0f, 0.0f}, .ColorRgba8 = Red},
                 {.Position = {2.0f, 1.0f}, .ColorRgba8 = Red}},
            .Indices = {0u, 1u, 2u},
        }
    );
    Test.Update();
    CHECK(ListRed() == std::vector<core::Vec2>{{1600.0f, 600.0f}, {1650.0f, 600.0f}, {1700.0f, 640.0f}});
}

TEST_CASE("Dragging a drag source onto a drop target asks for the target's action with the payload", "[ui][drag]") {
    EditorScreenWorld Test;
    Test.Press({1250.0f, 120.0f});
    Test.Point({1300.0f, 700.0f}, true);
    CHECK(
        Test.Release({1300.0f, 700.0f}).Actions ==
        Actions{{.Action = "editor.drop"_id, .Text = "engine://prefabs/crate.prefab.json"}}
    );

    Test.Press({1250.0f, 120.0f});
    Test.Point({1300.0f, 300.0f}, true);
    CHECK(Test.Release({1300.0f, 300.0f}).Actions.empty());

    Test.Press({1250.0f, 120.0f});
    Test.Point({1251.0f, 121.0f}, true);
    CHECK(Test.Release({1251.0f, 121.0f}).Actions == Actions{{.Action = "editor.pick"_id}});
}

TEST_CASE("A dragged node follows the pointer and goes back when it is let go", "[ui][drag]") {
    EditorScreenWorld Test;
    const auto DrawnAt = [&Test] {
        const world::World& World = Test.Ui.GetWorld();
        return World.Get<ui::NodeRuntimeComponent>(World.FindEntityByName("asset")).DrawCenterPixels;
    };
    Test.Update();
    const core::Vec2 Home = DrawnAt();
    Test.Press({1250.0f, 120.0f});
    Test.Point({1300.0f, 700.0f}, true);
    Test.Update();
    CHECK(DrawnAt() == Home + core::Vec2{50.0f, 580.0f});
    CHECK(Test.Release({1300.0f, 300.0f}).Actions.empty());
    Test.Update();
    CHECK(DrawnAt() == Home);
}

TEST_CASE("A held button or drag that the pointer never lets go of ends without a click or a drop", "[ui][drag]") {
    EditorScreenWorld Test;
    Test.Press({1250.0f, 120.0f});
    Test.Point({1300.0f, 700.0f}, true);
    // As when the window loses the focus: the button is up, but nobody released it.
    CHECK(Test.Point({1300.0f, 700.0f}, false).Actions.empty());
    CHECK(Test.Release({1300.0f, 700.0f}).Actions.empty());

    Test.Press({1250.0f, 120.0f});
    CHECK(Test.Point({1250.0f, 120.0f}, false).Actions.empty());
    CHECK(Test.Release({1250.0f, 120.0f}).Actions.empty());
}

TEST_CASE("Disabling a button ends the drag that holds it", "[ui][drag][splitter]") {
    EditorScreenWorld Test;
    const auto Disable = [&Test](std::string_view Name) {
        world::World& World = Test.Ui.GetWorld();
        World.Get<ui::ButtonComponent>(World.FindEntityByName(Name)).Disabled = true;
    };
    Test.Update();
    const core::Vec2 Home = Test.Placed("asset").DrawCenterPixels;
    Test.Press({1250.0f, 120.0f});
    Test.Point({1300.0f, 700.0f}, true);
    Test.Update();
    REQUIRE(Test.Placed("asset").DrawCenterPixels != Home);
    Disable("asset");
    Test.Point({1310.0f, 700.0f}, true);
    Test.Update();
    CHECK(Test.Placed("asset").DrawCenterPixels == Home);

    Test.Release({1310.0f, 700.0f});
    Test.Press({304.0f, 700.0f});
    Test.Point({404.0f, 700.0f}, true);
    REQUIRE(Test.Placed("left_pane").SizePixels.x == 400.0f);
    Disable("left_splitter");
    Test.Point({450.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 400.0f);
}

TEST_CASE("Editor widgets load only where they belong", "[ui][menu][tabs][splitter][drag]") {
    EditorScreenWorld Test;
    const auto Loads = [&](std::string_view Old, std::string_view New) {
        return Test.Ui.LoadScreen(ScreenPath, Edited(Old, New)).has_value();
    };
    CHECK(Loads(R"("Tooltip": {"DelaySec": 0},)", R"("Tooltip": {},)"));
    CHECK_FALSE(Loads(
        R"("Menu": {}, "ChildOf": {"Parent": "bar"}}},
    {"Name": "scene_popup")",
        R"("ChildOf": {"Parent": "bar"}}},
    {"Name": "scene_popup")"
    ));
    CHECK_FALSE(Loads(R"("ChildOf": {"Parent": "play"})", R"("ChildOf": {"Parent": "tab_row"})"));
    CHECK_FALSE(Loads(
        R"("TabPage": {"Name": "inspector"},
      "ChildOf": {"Parent": "tabs"})",
        R"("TabPage": {"Name": "inspector"},
      "ChildOf": {"Parent": "panes"})"
    ));
    CHECK_FALSE(Loads(R"("Target": "left_pane")", R"("Target": "view")"));
    CHECK_FALSE(Loads(R"("Target": "left_pane")", R"("Target": "no_such_pane")"));
    CHECK_FALSE(Loads(R"("Action": "editor.drop")", R"("Action": "editor.unknown")"));
}

namespace {

struct CountedWidgetItem {
    std::string Label;
    mutable u32 Reads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type = core::TypeBuilder<CountedWidgetItem>("Counted widget row")
                            .Field("Label", &CountedWidgetItem::Label)
                            .Build();
            auto& Read = Type.Fields.front().ReadJson;
            Read = [Original = Read](const void* Instance, core::FieldFilter Filter) {
                ++static_cast<const CountedWidgetItem*>(Instance)->Reads;
                return Original(Instance, Filter);
            };
            return Type;
        }();
        return Descriptor;
    }
};

struct HiddenListsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<CountedWidgetItem> TabItems;
    std::vector<CountedWidgetItem> MenuItems;
    std::vector<CountedWidgetItem> NoneItems;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<HiddenListsResource>("Lists inside inactive subtrees")
                .Field("TabItems", &HiddenListsResource::TabItems)
                .Field("MenuItems", &HiddenListsResource::MenuItems)
                .Field("NoneItems", &HiddenListsResource::NoneItems)
                .Build();
        return Descriptor;
    }
};

constexpr const char* HiddenListsScreen = R"({
  "SchemaVersion": 5,
  "Screen": "hidden_lists",
  "Entities": [
    {"Name": "bar", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "0px", "Width": "400px", "Height": "40px"}}},
    {"Name": "scene_menu", "Components": {
      "Node": {"Width": "100px", "Height": "40px"}, "Panel": {}, "Button": {"Style": "button"},
      "Menu": {}, "ChildOf": {"Parent": "bar"}}},
    {"Name": "scene_popup", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "100%", "Width": "200px",
               "FlexDirection": "Column"},
      "Panel": {"Style": "panel"}, "Popup": {}, "GlobalZIndex": {"Value": 1},
      "ChildOf": {"Parent": "scene_menu"}}},
    {"Name": "menu_list", "Components": {
      "Node": {"FlexDirection": "Column"},
      "UiList": {"From": "HiddenLists.MenuItems", "Template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"Parent": "scene_popup"}}},

    {"Name": "tabs", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "0px", "Top": "200px", "Width": "400px", "Height": "300px",
               "FlexDirection": "Column"},
      "Tabs": {"Selected": "hierarchy"}}},
    {"Name": "tab_row", "Components": {
      "Node": {"Height": "40px"}, "ChildOf": {"Parent": "tabs"}}},
    {"Name": "tab_hierarchy", "Components": {
      "Node": {"Width": "100px"}, "Panel": {}, "Button": {"Style": "button"},
      "TabButton": {"Page": "hierarchy"}, "ChildOf": {"Parent": "tab_row"}}},
    {"Name": "tab_inspector", "Components": {
      "Node": {"Width": "100px"}, "Panel": {}, "Button": {"Style": "button"},
      "TabButton": {"Page": "inspector"}, "ChildOf": {"Parent": "tab_row"}}},
    {"Name": "page_hierarchy", "Components": {
      "Node": {"FlexGrowFactor": 1}, "TabPage": {"Name": "hierarchy"},
      "ChildOf": {"Parent": "tabs"}}},
    {"Name": "page_inspector", "Components": {
      "Node": {"FlexGrowFactor": 1, "FlexDirection": "Column"}, "TabPage": {"Name": "inspector"},
      "ChildOf": {"Parent": "tabs"}}},
    {"Name": "inspector_list", "Components": {
      "Node": {"FlexDirection": "Column"},
      "UiList": {"From": "HiddenLists.TabItems", "Template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"Parent": "page_inspector"}}},

    {"Name": "none_box", "Components": {
      "Node": {"Display": "None", "FlexDirection": "Column"}}},
    {"Name": "none_list", "Components": {
      "Node": {"FlexDirection": "Column"},
      "UiList": {"From": "HiddenLists.NoneItems", "Template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"Parent": "none_box"}}}
  ]
})";

constexpr std::string_view WidgetRowTemplate = R"({
  "SchemaVersion": 5,
  "Screen": "widget_row",
  "Entities": [
    {"Name": "row", "Components": {
      "Node": {"Height": "24px"},
      "Text": {"Key": "file", "Style": "body"},
      "UiBind": {"Bindings": [{"To": "Text.Args.name", "From": "item.Label"}]}}}
  ]
})";

[[nodiscard]] u32 SumReads(const std::vector<CountedWidgetItem>& Items) {
    u32 Sum = 0;
    for (const CountedWidgetItem& Item : Items) {
        Sum += Item.Reads;
    }
    return Sum;
}

void ClearReads(std::vector<CountedWidgetItem>& Items) {
    for (CountedWidgetItem& Item : Items) {
        Item.Reads = 0;
    }
}

}  // namespace

TEST_CASE(
    "Lists inside unselected tab pages, closed menus or hidden nodes skip reading and spawning rows",
    "[ui][menu][tabs][list]"
) {
    world::World Game;
    Game.RegisterGameResource<HiddenListsResource>();
    auto& State = *Game.TryGetResource<HiddenListsResource>();
    State.TabItems = {{.Label = "a"}, {.Label = "b"}, {.Label = "c"}};
    State.MenuItems = {{.Label = "save"}, {.Label = "load"}};
    State.NoneItems = {{.Label = "hidden"}};

    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/widget_row.ui.json") {
                return std::vector<u8>(WidgetRowTemplate.begin(), WidgetRowTemplate.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/hidden_lists.ui.json", Parse(HiddenListsScreen)));

    const auto Update = [&] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    };
    const auto Click = [&](core::Vec2 At) {
        Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = true,
                .PointerDown = false,
                .PointerReleased = true,
            }
        );
        Update();
    };
    const auto SpawnedCount = [&](std::string_view ListName) -> usize {
        const auto* Runtime =
            Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(Ui.GetWorld().FindEntityByName(ListName));
        return Runtime != nullptr ? Runtime->RowEntities.size() : 0u;
    };

    Update();
    CHECK(SpawnedCount("inspector_list") == 0u);
    CHECK(SpawnedCount("menu_list") == 0u);
    CHECK(SpawnedCount("none_list") == 0u);
    CHECK(SumReads(State.TabItems) == 0u);
    CHECK(SumReads(State.MenuItems) == 0u);
    CHECK(SumReads(State.NoneItems) == 0u);

    Click({150.0f, 220.0f});
    CHECK(SpawnedCount("inspector_list") == 3u);
    CHECK(SumReads(State.TabItems) == 3u);
    CHECK(SumReads(State.MenuItems) == 0u);
    CHECK(SumReads(State.NoneItems) == 0u);

    Click({50.0f, 220.0f});
    CHECK(SpawnedCount("inspector_list") == 0u);
    ClearReads(State.TabItems);
    Update();
    CHECK(SumReads(State.TabItems) == 0u);

    Click(OnSceneMenu);
    CHECK(SpawnedCount("menu_list") == 2u);
    CHECK(SumReads(State.MenuItems) == 2u);

    Click(OnSceneMenu);
    CHECK(SpawnedCount("menu_list") == 0u);
    ClearReads(State.MenuItems);
    Update();
    CHECK(SumReads(State.MenuItems) == 0u);
}
