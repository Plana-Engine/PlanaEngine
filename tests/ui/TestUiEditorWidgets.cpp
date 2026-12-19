// Widgets an editor screen is built from: Menu (menu bar, submenus), Tooltip, Tabs, Splitter, TextureNode and drag and
// drop (DragSource onto DropTarget).

#include <algorithm>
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
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* EditorScreen = R"({
  "schema_version": 5,
  "screen": "editor",
  "entities": [
    {"uuid": "e0000000-0000-4000-8000-000000000001", "name": "bar", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "600px", "height": "40px"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000002", "name": "scene_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000001"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000003", "name": "scene_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000002"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000004", "name": "save", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.save"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000003"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000005", "name": "recent", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "Menu": {},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000003"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000006", "name": "recent_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "100%", "top": "0px", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 2},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000005"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000007", "name": "open_a", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.open_a"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000006"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000008", "name": "view_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000001"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000009", "name": "view_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000008"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000010", "name": "grid", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.grid"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000009"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000011", "name": "snap_item", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000009"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000012", "name": "snap", "components": {
      "Node": {"height": "40px", "width": "100%"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.snap"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000011"}}},

    {"uuid": "e0000000-0000-4000-8000-000000000020", "name": "play", "components": {
      "Node": {"position_type": "Absolute", "left": "1500px", "top": "0px", "width": "100px", "height": "40px"},
      "Panel": {"style": "button"}, "Button": {"style": "button"}, "UiAction": {"name": "editor.play"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000021", "name": "play_tip", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px", "height": "40px"},
      "Panel": {"style": "panel"}, "Tooltip": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000020"}}},

    {"uuid": "e0000000-0000-4000-8000-000000000030", "name": "tabs", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "200px", "width": "400px", "height": "300px",
               "flex_direction": "Column"},
      "Tabs": {"selected": "hierarchy"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000031", "name": "tab_row", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000030"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000032", "name": "tab_hierarchy", "components": {
      "Node": {"width": "100px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "TabButton": {"page": "hierarchy"}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000031"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000033", "name": "tab_inspector", "components": {
      "Node": {"width": "100px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "TabButton": {"page": "inspector"}, "UiAction": {"name": "editor.tab"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000031"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000034", "name": "page_hierarchy", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "hierarchy"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000030"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000035", "name": "page_inspector", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000030"}}},

    {"uuid": "e0000000-0000-4000-8000-000000000040", "name": "panes", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "600px", "width": "1000px", "height": "200px"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000041", "name": "left_pane", "components": {
      "Node": {"width": "300px"}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000042", "name": "left_splitter", "components": {
      "Node": {"width": "8px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "Splitter": {"target": "e0000000-0000-4000-8000-000000000041", "min_pixels": 64},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000043", "name": "middle_pane", "components": {
      "Node": {"flex_grow_factor": 1}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000044", "name": "right_splitter", "components": {
      "Node": {"width": "8px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "Splitter": {"target": "e0000000-0000-4000-8000-000000000045"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000045", "name": "right_pane", "components": {
      "Node": {"width": "200px"}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"}}},

    {"uuid": "e0000000-0000-4000-8000-000000000050", "name": "view", "components": {
      "Node": {"position_type": "Absolute", "left": "1200px", "top": "600px", "width": "320px", "height": "180px"},
      "TextureNode": {"texture": "viewport"}, "DropTarget": {"action": "editor.drop"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000051", "name": "asset", "components": {
      "Node": {"position_type": "Absolute", "left": "1200px", "top": "100px", "width": "200px", "height": "40px"},
      "Panel": {"style": "button"}, "Button": {"style": "button"}, "UiAction": {"name": "editor.pick"},
      "DragSource": {"payload": "engine://prefabs/crate.prefab.json"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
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

    ui::UiInputUse Click(core::Vec2 At) {
        ui::UiInputUse Use = Ui.HandleInput(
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

    ui::UiInputUse Point(core::Vec2 At, bool Down = false) {
        ui::UiInputUse Use =
            Ui.HandleInput(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerDown = Down});
        Update();
        return Use;
    }

    ui::UiInputUse Press(core::Vec2 At) {
        ui::UiInputUse Use = Ui.HandleInput(
            ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerPressed = true, .PointerDown = true}
        );
        Update();
        return Use;
    }

    ui::UiInputUse Release(core::Vec2 At) {
        ui::UiInputUse Use =
            Ui.HandleInput(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerReleased = true});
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

    (void)Test.Point(OnViewMenu);
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK(Test.Open("view_menu"));
    CHECK(Test.Placed("view_popup").Shown);
    CHECK_FALSE(Test.Placed("scene_popup").Shown);
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
    CHECK(Test.PanelStyle("view_menu") == "button_pressed"_id);

    (void)Test.Point(OnSceneMenu);
    CHECK(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("view_menu"));
    CHECK(Test.PanelStyle("scene_menu") == "button_pressed"_id);
    CHECK(Test.PanelStyle("view_menu") == "button"_id);

    CHECK(Test.Click(OnSceneMenu).Actions.empty());
    CHECK_FALSE(Test.Open("scene_menu"));
    (void)Test.Point(OnNothing);
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
    (void)Test.Point(OnViewMenu);
    CHECK_FALSE(Test.Open("view_menu"));
}

TEST_CASE("A menu item asks for its action and closes every open menu", "[ui][menu]") {
    EditorScreenWorld Test;
    (void)Test.Click(OnSceneMenu);
    CHECK(Test.Click(OnSave).Actions == Actions{{.Action = "editor.save"_id}});
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Placed("scene_popup").Shown);

    (void)Test.Click(OnSceneMenu);
    const ui::UiInputUse Outside = Test.Click(OnNothing);
    CHECK(Outside.PointerUsed);
    CHECK(Outside.Actions.empty());
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK(Test.PanelStyle("scene_menu") == "button"_id);
}

TEST_CASE("A menu item wrapped in a row node (a list item) asks for its action too", "[ui][menu]") {
    EditorScreenWorld Test;
    (void)Test.Click(OnViewMenu);
    CHECK(Test.Click(core::Vec2{150.0f, 100.0f}).Actions == Actions{{.Action = "editor.snap"_id}});
    CHECK_FALSE(Test.Open("view_menu"));
}

TEST_CASE("A submenu opens when pointed at and closes when another item is", "[ui][menu]") {
    EditorScreenWorld Test;
    (void)Test.Click(OnSceneMenu);
    (void)Test.Point(OnRecent);
    CHECK(Test.Open("scene_menu"));
    CHECK(Test.Open("recent"));
    CHECK(Test.Placed("open_a").PositionPixels == core::Vec2{200.0f, 80.0f});
    CHECK(Test.Placed("open_a").StackIndex > Test.Placed("save").StackIndex);

    (void)Test.Point(OnSave);
    CHECK(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("recent"));

    (void)Test.Point(OnRecent);
    (void)Test.Point(OnOpenA);
    CHECK(Test.Open("recent"));
    CHECK(Test.Click(OnOpenA).Actions == Actions{{.Action = "editor.open_a"_id}});
    CHECK_FALSE(Test.Open("scene_menu"));
    CHECK_FALSE(Test.Open("recent"));
}

TEST_CASE("A tooltip shows only while the pointer is on its button", "[ui][tooltip]") {
    EditorScreenWorld Test;
    CHECK_FALSE(Test.Placed("play_tip").Shown);
    (void)Test.Point({1550.0f, 20.0f});
    CHECK(Test.Interaction("play") == ui::UiInteraction::Hovered);
    CHECK(Test.Placed("play_tip").Shown);
    CHECK(Test.Placed("play_tip").PositionPixels == core::Vec2{1500.0f, 40.0f});
    (void)Test.Point(OnNothing);
    CHECK_FALSE(Test.Placed("play_tip").Shown);
}

TEST_CASE("Tabs show the selected page, which takes the room of the others", "[ui][tabs]") {
    EditorScreenWorld Test;
    CHECK(Test.Placed("page_hierarchy").Shown);
    CHECK(Test.Placed("page_hierarchy").SizePixels == core::Vec2{400.0f, 260.0f});
    CHECK_FALSE(Test.Placed("page_inspector").Shown);
    CHECK(Test.PanelStyle("tab_hierarchy") == "button_pressed"_id);
    CHECK(Test.PanelStyle("tab_inspector") == "button"_id);

    (void)Test.Click({50.0f, 220.0f});
    const ui::UiInputUse Chosen = Test.Click({150.0f, 220.0f});
    CHECK(Chosen.Actions == Actions{{.Action = "editor.tab"_id, .Input = 0.0f, .Text = "inspector"}});
    CHECK(Test.Ui.GetWorld().Get<ui::TabsComponent>(Test.Find("tabs")).Selected == "inspector"_id);
    CHECK_FALSE(Test.Placed("page_hierarchy").Shown);
    CHECK(Test.Placed("page_inspector").Shown);
    CHECK(Test.Placed("page_inspector").PositionPixels == core::Vec2{0.0f, 240.0f});
    (void)Test.Point(OnNothing);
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

    (void)Test.Press({304.0f, 700.0f});
    (void)Test.Point({404.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 400.0f);
    CHECK(Test.Placed("left_splitter").PositionPixels.x == 400.0f);
    (void)Test.Point({0.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 64.0f);
    CHECK(Test.Release({0.0f, 700.0f}).Actions.empty());
    (void)Test.Point({300.0f, 700.0f}, true);
    CHECK(Test.Placed("left_pane").SizePixels.x == 64.0f);

    REQUIRE(Test.Placed("right_pane").SizePixels.x == 200.0f);
    const f32 Grip = Test.Placed("right_splitter").PositionPixels.x + 4.0f;
    (void)Test.Press({Grip, 700.0f});
    (void)Test.Point({Grip - 50.0f, 700.0f}, true);
    (void)Test.Release({Grip - 50.0f, 700.0f});
    CHECK(Test.Placed("right_pane").SizePixels.x == 250.0f);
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

TEST_CASE("Dragging a drag source onto a drop target asks for the target's action with the payload", "[ui][drag]") {
    EditorScreenWorld Test;
    (void)Test.Press({1250.0f, 120.0f});
    (void)Test.Point({1300.0f, 700.0f}, true);
    CHECK(
        Test.Release({1300.0f, 700.0f}).Actions ==
        Actions{{.Action = "editor.drop"_id, .Input = 0.0f, .Text = "engine://prefabs/crate.prefab.json"}}
    );

    (void)Test.Press({1250.0f, 120.0f});
    (void)Test.Point({1300.0f, 300.0f}, true);
    CHECK(Test.Release({1300.0f, 300.0f}).Actions.empty());

    (void)Test.Press({1250.0f, 120.0f});
    (void)Test.Point({1251.0f, 121.0f}, true);
    CHECK(Test.Release({1251.0f, 121.0f}).Actions == Actions{{.Action = "editor.pick"_id}});
}

TEST_CASE("Editor widgets load only where they belong", "[ui][menu][tabs][splitter][drag]") {
    EditorScreenWorld Test;
    const auto Loads = [&](std::string_view Old, std::string_view New) {
        return Test.Ui.LoadScreen(ScreenPath, Edited(Old, New)).has_value();
    };
    CHECK(Loads(R"("Tooltip": {},)", R"("Tooltip": {},)"));
    CHECK_FALSE(Loads(
        R"("Menu": {}, "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000001"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000003")",
        R"("ChildOf": {"parent": "e0000000-0000-4000-8000-000000000001"}}},
    {"uuid": "e0000000-0000-4000-8000-000000000003")"
    ));
    CHECK_FALSE(Loads(
        R"("ChildOf": {"parent": "e0000000-0000-4000-8000-000000000020"})",
        R"("ChildOf": {"parent": "e0000000-0000-4000-8000-000000000031"})"
    ));
    CHECK_FALSE(Loads(
        R"("TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000030"})",
        R"("TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "e0000000-0000-4000-8000-000000000040"})"
    ));
    CHECK_FALSE(Loads(
        R"("target": "e0000000-0000-4000-8000-000000000041")",
        R"("target": "e0000000-0000-4000-8000-000000000050")"
    ));
    CHECK_FALSE(Loads(R"("action": "editor.drop")", R"("action": "editor.unknown")"));
}

namespace {

struct CountedWidgetItem {
    std::string Label;
    mutable u32 Reads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type = core::TypeBuilder<CountedWidgetItem>("CountedWidgetItem", "Counted widget row")
                            .Field("Label", &CountedWidgetItem::Label)
                            .Build();
            auto& Read = Type.Fields.front().ReadJson;
            Read = [Original = Read](const void* Instance) {
                ++static_cast<const CountedWidgetItem*>(Instance)->Reads;
                return Original(Instance);
            };
            return Type;
        }();
        return Descriptor;
    }
};

struct HiddenListsResource {
    static constexpr std::string_view ResourceName = "HiddenLists";
    std::vector<CountedWidgetItem> TabItems;
    std::vector<CountedWidgetItem> MenuItems;
    std::vector<CountedWidgetItem> NoneItems;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<HiddenListsResource>("HiddenLists", "Lists inside inactive subtrees")
                .Field("TabItems", &HiddenListsResource::TabItems)
                .Field("MenuItems", &HiddenListsResource::MenuItems)
                .Field("NoneItems", &HiddenListsResource::NoneItems)
                .Build();
        return Descriptor;
    }
};

constexpr const char* HiddenListsScreen = R"({
  "schema_version": 5,
  "screen": "hidden_lists",
  "entities": [
    {"uuid": "e2000000-0000-4000-8000-000000000001", "name": "bar", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "height": "40px"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000002", "name": "scene_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000001"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000003", "name": "scene_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000002"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000004", "name": "menu_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenLists.menu_items", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000003"}}},

    {"uuid": "e2000000-0000-4000-8000-000000000010", "name": "tabs", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "200px", "width": "400px", "height": "300px",
               "flex_direction": "Column"},
      "Tabs": {"selected": "hierarchy"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000011", "name": "tab_row", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000010"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000012", "name": "tab_hierarchy", "components": {
      "Node": {"width": "100px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "TabButton": {"page": "hierarchy"}, "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000011"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000013", "name": "tab_inspector", "components": {
      "Node": {"width": "100px"}, "Panel": {"style": "button"}, "Button": {"style": "button"},
      "TabButton": {"page": "inspector"}, "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000011"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000014", "name": "page_hierarchy", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "hierarchy"},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000010"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000015", "name": "page_inspector", "components": {
      "Node": {"flex_grow_factor": 1, "flex_direction": "Column"}, "TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000010"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000016", "name": "inspector_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenLists.tab_items", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000015"}}},

    {"uuid": "e2000000-0000-4000-8000-000000000020", "name": "none_box", "components": {
      "Node": {"display": "None", "flex_direction": "Column"}}},
    {"uuid": "e2000000-0000-4000-8000-000000000021", "name": "none_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenLists.none_items", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "e2000000-0000-4000-8000-000000000020"}}}
  ]
})";

constexpr std::string_view WidgetRowTemplate = R"({
  "schema_version": 5,
  "screen": "widget_row",
  "entities": [
    {"uuid": "e2000000-0000-4000-8000-0000000000a1", "name": "row", "components": {
      "Node": {"height": "24px"},
      "Text": {"key": "file", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item.label"}]}}}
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
        (void)Ui.HandleInput(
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
        return Runtime != nullptr ? Runtime->Items.size() : 0u;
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
