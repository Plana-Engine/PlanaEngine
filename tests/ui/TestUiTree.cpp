#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct OutlineItem {
    std::string Name;
    u32 Depth = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<OutlineItem>("Test tree item")
                                                           .Field("Name", &OutlineItem::Name)
                                                           .Field("Depth", &OutlineItem::Depth)
                                                           .Build();
        return Descriptor;
    }
};

struct OutlineResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<OutlineItem> Items;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<OutlineResource>("Test scene outline").Field("Items", &OutlineResource::Items).Build();
        return Descriptor;
    }
};

constexpr const char* OutlineScreen = R"({
  "SchemaVersion": 5,
  "Screen": "outline",
  "InputMode": "menu",
  "Entities": [
    {"Name": "outline", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "600px", "Height": "400px",
               "OverflowY": "Scroll"},
      "ScrollPosition": {},
      "UiList": {"From": "Outline.Items", "Template": "game://ui/outline_row.ui.json", "Virtual": true},
      "UiTree": {"IndentPixels": 20}}}
  ]
})";

constexpr const char* RowTemplate = R"({
  "SchemaVersion": 5,
  "Screen": "outline_row",
  "Entities": [
    {"Name": "row", "Components": {
      "Node": {"Height": "40px", "FlexDirection": "Row"}}},
    {"Name": "toggle", "Components": {
      "Node": {"Width": "40px", "Height": "40px"},
      "Button": {"Style": "row"},
      "Checkbox": {"Style": "checkbox"},
      "TreeToggle": {},
      "Visibility": {"Value": "Inherited"},
      "ChildOf": {"Parent": "row"}}},
    {"Name": "label", "Components": {
      "Node": {},
      "Text": {"Key": "file", "Style": "body"},
      "UiBind": {"Bindings": [{"To": "Text.Args.name", "From": "item.Name"}]},
      "ChildOf": {"Parent": "row"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

core::Json Edited(std::string_view Text, std::string_view Old, std::string_view New) {
    std::string Changed(Text);
    const usize At = Changed.find(Old);
    REQUIRE(At != std::string::npos);
    Changed.replace(At, Old.size(), New);
    return Parse(Changed);
}

struct OutlineWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/outline_row.ui.json") {
                const std::string_view Text = RowTemplate;
                return std::vector<u8>(Text.begin(), Text.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};

    OutlineWorld() {
        Game.RegisterGameResource<OutlineResource>();
        // level
        //   room
        //     lamp
        //     chair
        //   hall
        // props
        Game.TryGetResource<OutlineResource>()->Items = {
            {.Name = "level", .Depth = 0},
            {.Name = "room", .Depth = 1},
            {.Name = "lamp", .Depth = 2},
            {.Name = "chair", .Depth = 2},
            {.Name = "hall", .Depth = 1},
            {.Name = "props", .Depth = 0},
        };
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        REQUIRE(Ui.LoadScreen("game://ui/outline.ui.json", Parse(OutlineScreen)));
        Update();
        Update();
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    world::EntityId List() {
        return Ui.GetWorld().FindEntityByName("outline");
    }

    const ui::UiListRuntimeComponent& Rows() {
        const auto* Rows = Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(List());
        REQUIRE(Rows != nullptr);
        return *Rows;
    }

    world::EntityId RowOf(u32 Item) {
        const ui::UiListRuntimeComponent& Shown = Rows();
        for (usize Row = 0; Row < Shown.RowEntities.size(); ++Row) {
            if (Shown.RowItemIndexes[Row] == Item) {
                return Ui.GetWorld().Resolve(Shown.RowEntities[Row]);
            }
        }
        return {};
    }

    world::EntityId ChildNamed(world::EntityId Row, std::string_view Name) {
        world::EntityId Found{};
        Ui.GetWorld().Each<world::NameComponent, world::ChildOfComponent>(
            [&](world::EntityId Entity, const world::NameComponent& Named, const world::ChildOfComponent& Parent) {
                if (Named.Name == Name && Ui.GetWorld().Resolve(Parent.Parent) == Row) {
                    Found = Entity;
                }
            }
        );
        return Found;
    }

    world::EntityId ToggleOf(u32 Item) {
        return ChildNamed(RowOf(Item), "toggle");
    }

    void ClickToggle(u32 Item) {
        const auto& Placed = Ui.GetWorld().Get<ui::NodeRuntimeComponent>(ToggleOf(Item));
        const core::Vec2 Center = Placed.PositionPixels + (Placed.SizePixels * 0.5f);
        Ui.HandleInput(
            ui::UiInput{.PointerPresent = true, .PointerPixels = Center, .PointerPressed = true, .PointerDown = true}
        );
        Update();
        Ui.HandleInput(ui::UiInput{.PointerPresent = true, .PointerPixels = Center, .PointerReleased = true});
        Update();
    }
};

}  // namespace

TEST_CASE("A tree starts with its roots shown and its other items collapsed", "[ui][tree]") {
    OutlineWorld Test;
    CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0, 5});
    CHECK(Test.Rows().ShownItemCount == 2u);
    CHECK(Test.Ui.GetWorld().Get<world::VisibilityComponent>(Test.ToggleOf(0)).Value == world::Visibility::Inherited);
    CHECK(Test.Ui.GetWorld().Get<world::VisibilityComponent>(Test.ToggleOf(5)).Value == world::Visibility::Hidden);
    CHECK_FALSE(Test.Ui.GetWorld().Get<ui::CheckboxComponent>(Test.ToggleOf(0)).Checked);
}

TEST_CASE("A tree toggle expands and collapses its item", "[ui][tree]") {
    OutlineWorld Test;
    Test.ClickToggle(0);
    CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0, 1, 4, 5});
    CHECK(Test.Ui.GetWorld().Get<ui::CheckboxComponent>(Test.ToggleOf(0)).Checked);
    CHECK(Test.Ui.GetWorld().Get<ui::UiTreeRuntimeComponent>(Test.List()).Expanded == std::vector<u32>{0});

    const core::Vec2 ListAt = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.List()).PositionPixels;
    const auto& Hall = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.RowOf(4));
    const f32 Factor = 1.0f;
    CHECK(Hall.PositionPixels == ListAt + (core::Vec2{20.0f, 2.0f * 40.0f} * Factor));

    Test.ClickToggle(1);
    CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0, 1, 2, 3, 4, 5});
    const auto& Lamp = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.RowOf(2));
    CHECK(Lamp.PositionPixels == ListAt + (core::Vec2{40.0f, 2.0f * 40.0f} * Factor));

    SECTION("collapsing an item hides its whole subtree and keeps what is expanded under it") {
        Test.ClickToggle(0);
        CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0, 5});
        Test.ClickToggle(0);
        CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0, 1, 2, 3, 4, 5});
    }

    SECTION("a shorter array drops what was expanded past its end") {
        Test.Game.TryGetResource<OutlineResource>()->Items.resize(1);
        Test.Update();
        CHECK(Test.Rows().RowItemIndexes == std::vector<u32>{0});
        CHECK(Test.Ui.GetWorld().Get<ui::UiTreeRuntimeComponent>(Test.List()).Expanded == std::vector<u32>{0});
        CHECK(Test.Ui.GetWorld().Get<world::VisibilityComponent>(Test.ToggleOf(0)).Value == world::Visibility::Hidden);
    }
}

TEST_CASE("A tree that is not a virtual list is refused", "[ui][tree]") {
    test::ScopedConsoleSilence Quiet;
    OutlineWorld Test;
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/outline.ui.json", Edited(OutlineScreen, R"(, "Virtual": true)", "")));
}
