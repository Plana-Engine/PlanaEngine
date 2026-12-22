#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr u32 IconTexture = 41u;
constexpr u32 FrameTexture = 42u;

std::optional<ui::UiImageInfo> ResolveTestImage(std::string_view Path) {
    if (Path == "game://ui/icon.png") {
        return ui::UiImageInfo{.BindlessTextureIndex = IconTexture, .SizePixels = core::Vec2{16.0f, 16.0f}};
    }
    if (Path == "game://ui/frame.png") {
        return ui::UiImageInfo{.BindlessTextureIndex = FrameTexture, .SizePixels = core::Vec2{48.0f, 48.0f}};
    }
    return std::nullopt;
}

struct ScrollTestWorld {
    std::vector<std::string> Asked;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = test::MakeContentFileReader(),
        .ResolveImage = [this](std::string_view Path) {
            Asked.emplace_back(Path);
            return ResolveTestImage(Path);
        },
    }};

    ScrollTestWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
    }

    world::World& Entities() {
        return Ui.GetWorld();
    }

    world::EntityId Spawn(const ui::NodeComponent& Node, world::EntityId Parent = {}) {
        const world::EntityId Entity = Entities().Spawn();
        Entities().AddOrReplace<ui::NodeComponent>(Entity, Node);
        if (Parent.IsValid()) {
            Entities().AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = Entities().MakeRef(Parent)}
            );
        }
        return Entity;
    }

    void Update(u64 ImageRevision = 0) {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{
                .DeltaSec = 1.0 / 60.0,
                .DisplayWidthPixels = 1920,
                .DisplayHeightPixels = 1080,
                .ImageRevision = ImageRevision,
            }
        ));
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

ui::NodeComponent Box(f32 WidthPixels, f32 HeightPixels) {
    ui::NodeComponent Node{};
    Node.Width = ui::UiLength::Px(WidthPixels);
    Node.Height = ui::UiLength::Px(HeightPixels);
    Node.FlexShrinkFactor = 0.0f;
    return Node;
}

struct ScrollList {
    world::EntityId List;
    std::vector<world::EntityId> Rows;
};

ScrollList MakeScrollList(ScrollTestWorld& Test, ui::UiOverflow Overflow) {
    ui::NodeComponent RootNode{};
    RootNode.Width = ui::UiLength::Percent(100.0f);
    RootNode.Height = ui::UiLength::Percent(100.0f);
    RootNode.Padding.Left = ui::UiLength::Px(100.0f);
    RootNode.Padding.Top = ui::UiLength::Px(100.0f);
    RootNode.AlignItems = ui::UiAlignItems::FlexStart;
    const world::EntityId Root = Test.Spawn(RootNode);
    ui::NodeComponent ListNode = Box(200.0f, 300.0f);
    ListNode.FlexDirection = ui::UiFlexDirection::Column;
    ListNode.Border = {.LeftPixels = 10.0f, .RightPixels = 10.0f, .TopPixels = 10.0f, .BottomPixels = 10.0f};
    ListNode.OverflowY = Overflow;
    ScrollList Out{.List = Test.Spawn(ListNode, Root)};
    const core::StringId Gray = test::AddPanelStyle(Test.Ui, "gray", core::Vec4{0.5f, 0.5f, 0.5f, 1.0f});
    for (u32 Row = 0; Row < 10; ++Row) {
        const world::EntityId RowEntity = Test.Spawn(Box(180.0f, 50.0f), Out.List);
        Test.Entities().AddOrReplace<ui::PanelComponent>(RowEntity, ui::PanelComponent{.Style = Gray});
        Out.Rows.push_back(RowEntity);
    }
    return Out;
}

}  // namespace

TEST_CASE("A scrolling Node moves its children by its ScrollPosition, kept inside their extent", "[ui][scroll]") {
    ScrollTestWorld Test;
    const ScrollList List = MakeScrollList(Test, ui::UiOverflow::Scroll);
    Test.Update();
    CHECK(Test.Placed(List.List).ContentSizePixels.y == 500.0f);
    CHECK(Test.Placed(List.List).ScrollOffsetPixels.y == 0.0f);
    CHECK(Test.Placed(List.Rows[0]).PositionPixels.y == 110.0f);

    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{30.0f, 120.0f}}
    );
    Test.Update();
    CHECK(Test.Placed(List.List).ScrollOffsetPixels == core::Vec2{0.0f, 120.0f});
    CHECK(Test.Placed(List.Rows[0]).PositionPixels.y == -10.0f);
    CHECK(Test.Placed(List.Rows[0]).PositionPixels.x == 110.0f);
    CHECK(Test.Placed(List.Rows[3]).PositionPixels.y == 140.0f);

    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, 9000.0f}}
    );
    Test.Update();
    CHECK(Test.Placed(List.List).ScrollOffsetPixels.y == 220.0f);
    CHECK(Test.Placed(List.Rows[9]).PositionPixels.y + 50.0f == 390.0f);
    CHECK(Test.Entities().Get<ui::ScrollPositionComponent>(List.List).OffsetPixels.y == 9000.0f);

    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, -5.0f}}
    );
    Test.Update();
    CHECK(Test.Placed(List.List).ScrollOffsetPixels.y == 0.0f);
}

TEST_CASE("The wheel scrolls a list only when no button outside the list covers it", "[ui][scroll][focus]") {
    ScrollTestWorld Test;
    const std::optional<core::Json> Screen = core::Json::Parse(R"({
      "schema_version": 5,
      "screen": "covered",
      "input_mode": "menu",
      "entities": [
        {"name": "list", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "200px", "height": "100px",
                   "flex_direction": "Column", "overflow_y": "Scroll"},
          "ScrollPosition": {}}},
        {"name": "row", "components": {
          "Node": {"width": "200px", "height": "900px", "flex_shrink_factor": 0.0},
          "Button": {"style": "row"},
          "ChildOf": {"parent": "list"}}},
        {"name": "dialog", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "100%", "height": "100%",
                   "display": "None"},
          "Button": {"style": "row"},
          "GlobalZIndex": {"value": 1}}}
      ]
    })");
    REQUIRE(Screen.has_value());
    REQUIRE(Test.Ui.LoadScreen("game://ui/covered.ui.json", Screen.value_or(core::Json())));
    const ui::UiInput WheelDown{
        .PointerPresent = true,
        .PointerPixels = core::Vec2{50.0f, 50.0f},
        .WheelSteps = -1.0f,
    };
    const world::EntityId List = Test.Entities().FindEntityByName("list");
    const auto Offset = [&] {
        return Test.Entities().Get<ui::ScrollPositionComponent>(List).OffsetPixels.y;
    };

    Test.Update();
    CHECK(Test.Ui.HandleInput(WheelDown).WheelUsed);
    const f32 Scrolled = Offset();
    CHECK(Scrolled > 0.0f);

    Test.Entities().Get<ui::NodeComponent>(Test.Entities().FindEntityByName("dialog")).Display = ui::UiDisplay::Flex;
    Test.Update();
    CHECK_FALSE(Test.Ui.HandleInput(WheelDown).WheelUsed);
    CHECK(Offset() == Scrolled);
}

TEST_CASE("Clipping cuts children to the padding box and skips those outside it", "[ui][scroll]") {
    ScrollTestWorld Test;
    const ScrollList List = MakeScrollList(Test, ui::UiOverflow::Scroll);
    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, 75.0f}}
    );
    Test.Update();
    const ui::NodeRuntimeComponent& Row = Test.Placed(List.Rows[0]);
    CHECK(Row.ClipMinPixels == core::Vec2{0.0f, 110.0f});
    CHECK(Row.ClipMaxPixels == core::Vec2{1920.0f, 390.0f});
    CHECK(Test.Placed(List.List).ClipMaxPixels == core::Vec2{1920.0f, 1080.0f});

    const core::UiDrawList& Drawn = Test.Ui.GetDrawList();
    REQUIRE(Drawn.Commands.size() == 7u);
    for (const core::UiDrawCommand& Command : Drawn.Commands) {
        CHECK(Command.Scissor.X == 0);
        CHECK(Command.Scissor.Y == 110);
        CHECK(Command.Scissor.Width == 1920u);
        CHECK(Command.Scissor.Height == 280u);
    }
}

TEST_CASE("Overflow Visible neither clips nor scrolls", "[ui][scroll]") {
    ScrollTestWorld Test;
    const ScrollList List = MakeScrollList(Test, ui::UiOverflow::Visible);
    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, 75.0f}}
    );
    Test.Update();
    CHECK(Test.Placed(List.List).ScrollOffsetPixels.y == 0.0f);
    CHECK(Test.Placed(List.Rows[9]).ClipMaxPixels == core::Vec2{1920.0f, 1080.0f});
    CHECK(Test.Ui.GetDrawList().Commands.size() == 10u);
}

TEST_CASE("Overflow Clip cuts without scrolling, one axis at a time", "[ui][scroll]") {
    ScrollTestWorld Test;
    const ScrollList List = MakeScrollList(Test, ui::UiOverflow::Clip);
    Test.Entities().AddOrReplace<ui::ScrollPositionComponent>(
        List.List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, 75.0f}}
    );
    Test.Update();
    CHECK(Test.Placed(List.List).ScrollOffsetPixels.y == 0.0f);
    CHECK(Test.Placed(List.Rows[0]).ClipMinPixels == core::Vec2{0.0f, 110.0f});
    CHECK(Test.Placed(List.Rows[0]).ClipMaxPixels == core::Vec2{1920.0f, 390.0f});
    CHECK(Test.Ui.GetDrawList().Commands.size() == 6u);
}

TEST_CASE("Nested clipping Nodes clip to where both boxes overlap", "[ui][scroll]") {
    ScrollTestWorld Test;
    const ScrollList List = MakeScrollList(Test, ui::UiOverflow::Clip);
    ui::NodeComponent Inner = Box(300.0f, 30.0f);
    Inner.OverflowX = ui::UiOverflow::Clip;
    Inner.OverflowY = ui::UiOverflow::Clip;
    Test.Entities().AddOrReplace<ui::NodeComponent>(List.Rows[0], Inner);
    const world::EntityId Leaf = Test.Spawn(Box(400.0f, 100.0f), List.Rows[0]);
    Test.Update();
    CHECK(Test.Placed(Leaf).ClipMinPixels == core::Vec2{110.0f, 110.0f});
    CHECK(Test.Placed(Leaf).ClipMaxPixels == core::Vec2{410.0f, 140.0f});
}

TEST_CASE("An ImageNode draws its image over its box once the renderer has it", "[ui][image]") {
    ScrollTestWorld Test;
    const world::EntityId Icon = Test.Spawn(Box(64.0f, 64.0f));
    Test.Entities().AddOrReplace<ui::ImageNodeComponent>(Icon, ui::ImageNodeComponent{.Image = "game://ui/icon.png"});
    const world::EntityId Missing = Test.Spawn(Box(64.0f, 64.0f));
    Test.Entities().AddOrReplace<ui::ImageNodeComponent>(
        Missing,
        ui::ImageNodeComponent{.Image = "game://ui/missing.png"}
    );
    Test.Update();
    const core::UiDrawList& Drawn = Test.Ui.GetDrawList();
    REQUIRE(Drawn.Commands.size() == 1u);
    CHECK(Drawn.Commands[0].Kind == core::UiShapeKind::Rect);
    CHECK(Drawn.Commands[0].BindlessTextureIndex == IconTexture);
    CHECK(Drawn.Commands[0].Rect.Size == core::Vec2{64.0f, 64.0f});

    Test.Update();
    CHECK(std::ranges::count(Test.Asked, std::string("game://ui/icon.png")) == 1);
    CHECK(std::ranges::count(Test.Asked, std::string("game://ui/missing.png")) == 2);
    CHECK(Test.Ui.Inspect()["images"] == core::Json(1u));
}

TEST_CASE("A new image revision resolves an ImageNode's image again", "[ui][image]") {
    ScrollTestWorld Test;
    const world::EntityId Icon = Test.Spawn(Box(64.0f, 64.0f));
    Test.Entities().AddOrReplace<ui::ImageNodeComponent>(Icon, ui::ImageNodeComponent{.Image = "game://ui/icon.png"});
    Test.Update();
    Test.Update(1);
    CHECK(Test.Asked.size() == 2u);
    Test.Update(1);
    CHECK(Test.Asked.size() == 2u);
}

TEST_CASE("A panel style image draws as a 9-slice over the fill", "[ui][image]") {
    ScrollTestWorld Test;
    ui::UiPanelStyle Framed{
        .BackgroundColor = core::Vec4{0.1f, 0.1f, 0.1f, 1.0f},
        .Image = "game://ui/frame.png",
        .SlicePixels = core::Vec4{12.0f},
    };
    Test.Ui.GetWorld().TryGetResource<ui::UiStyles>()->PanelStyles.insert_or_assign("framed"_id, Framed);
    const world::EntityId Panel = Test.Spawn(Box(300.0f, 120.0f));
    Test.Entities().AddOrReplace<ui::PanelComponent>(Panel, ui::PanelComponent{.Style = "framed"_id});
    Test.Update();
    const core::UiDrawList& Drawn = Test.Ui.GetDrawList();
    REQUIRE(Drawn.Commands.size() == 2u);
    CHECK(Drawn.Commands[0].Kind == core::UiShapeKind::Rect);
    CHECK(Drawn.Commands[1].Kind == core::UiShapeKind::Triangles);
    CHECK(Drawn.Commands[1].BindlessTextureIndex == FrameTexture);
    CHECK(Drawn.Commands[1].IndexCount == 54u);
}

TEST_CASE("Panel style images read from the style files", "[ui][image][style]") {
    const auto Read = [](const char* Panel) {
        std::optional<core::Json> File = core::Json::Parse(
            std::string(R"({"palette": {"gold": [1, 0.8, 0, 1]}, "panel_styles": {"framed": )") + Panel + "}}"
        );
        REQUIRE(File.has_value());
        const std::vector<core::Json> Files = {std::move(File).value_or(core::Json())};
        return ui::UiStyles::FromJson(Files);
    };
    const core::Result<ui::UiStyles> Styles =
        Read(R"({"image": "game://ui/frame.png", "slice_pixels": [4, 5, 6, 7], "image_color": "gold"})");
    REQUIRE(Styles);
    const ui::UiPanelStyle* Framed = Styles->FindPanel("framed"_id);
    REQUIRE(Framed != nullptr);
    CHECK(Framed->Image == "game://ui/frame.png");
    CHECK(Framed->SlicePixels == core::Vec4{4.0f, 5.0f, 6.0f, 7.0f});
    CHECK(Framed->ImageColor == core::Vec4{1.0f, 0.8f, 0.0f, 1.0f});

    const test::ScopedConsoleSilence ConsoleSilence;
    CHECK_FALSE(Read(R"({"image": "game://ui/frame.png", "slice_pixels": [4, -1, 6, 7]})"));
    CHECK_FALSE(Read(R"({"slice_pixels": [4, 4, 4, 4]})"));
    CHECK_FALSE(Read(R"({"image": "game://ui/frame.png", "image_color": "silver"})"));
}

TEST_CASE("A binding sets an ImageNode's image", "[ui][image][bind]") {
    const auto Binding = core::FieldCodec<ui::UiBinding>::FromJson(
        core::Json::Parse(R"({"to": "ImageNode.image", "from": "item.icon"})").value_or(core::Json())
    );
    REQUIRE(Binding);
    CHECK(Binding->To == ui::UiBindTarget::Image);
}
