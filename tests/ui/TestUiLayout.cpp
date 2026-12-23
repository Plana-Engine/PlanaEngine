#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;

namespace {

struct UiTestWorld {
    ui::UiWorld Ui;

    UiTestWorld() {
        REQUIRE(ui::RegisterUi(Ui));
    }

    world::World& Entities() {
        return Ui.GetWorld();
    }

    world::EntityId Spawn(const ui::NodeComponent& Node, world::EntityId Parent = {}) {
        world::World& Target = Entities();
        const world::EntityId Entity = Target.Spawn();
        Target.AddOrReplace<ui::NodeComponent>(Entity, Node);
        if (Parent.IsValid()) {
            Target.AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = Target.MakeRef(Parent)}
            );
        }
        return Entity;
    }

    void Update(u32 Width, u32 Height, ui::UiSafeArea SafeArea = {}) {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{
                .DeltaSec = 1.0 / 60.0,
                .DisplayWidthPixels = Width,
                .DisplayHeightPixels = Height,
                .SafeArea = SafeArea,
            }
        ));
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

ui::NodeComponent FullScreenColumn(f32 PaddingPixels) {
    ui::NodeComponent Node{};
    Node.Width = ui::UiLength::Percent(100.0f);
    Node.Height = ui::UiLength::Percent(100.0f);
    Node.FlexDirection = ui::UiFlexDirection::Column;
    Node.Padding = {
        .Left = ui::UiLength::Px(PaddingPixels),
        .Right = ui::UiLength::Px(PaddingPixels),
        .Top = ui::UiLength::Px(PaddingPixels),
        .Bottom = ui::UiLength::Px(PaddingPixels),
    };
    return Node;
}

void CheckBox(const ui::NodeRuntimeComponent& Placed, f32 X, f32 Y, f32 Width, f32 Height) {
    CHECK(Placed.PositionPixels.x == Approx(X));
    CHECK(Placed.PositionPixels.y == Approx(Y));
    CHECK(Placed.SizePixels.x == Approx(Width));
    CHECK(Placed.SizePixels.y == Approx(Height));
}

std::string ReadLength(const char* Text, std::optional<ui::UiLength>& Out) {
    Out.reset();
    core::Result<ui::UiLength> Value = core::FieldCodec<ui::UiLength>::FromJson(core::Json(std::string(Text)));
    if (!Value) {
        return Value.error().Message;
    }
    Out = *Value;
    return {};
}

}  // namespace

TEST_CASE("UiLength reads and writes auto, pixels and percentages as strings only", "[ui]") {
    std::optional<ui::UiLength> Value;
    CHECK(ReadLength("auto", Value).empty());
    CHECK(Value == ui::UiLength::Auto());
    CHECK(ReadLength("12px", Value).empty());
    CHECK(Value == ui::UiLength::Px(12.0f));
    CHECK(ReadLength("-4.5px", Value).empty());
    CHECK(Value == ui::UiLength::Px(-4.5f));
    CHECK(ReadLength("50%", Value).empty());
    CHECK(Value == ui::UiLength::Percent(50.0f));
    for (const char* Bad : {"12", "px", "%", "abc%", "12 px", "1e999px", ""}) {
        INFO(Bad);
        CHECK_FALSE(ReadLength(Bad, Value).empty());
        CHECK_FALSE(Value.has_value());
    }
    CHECK_FALSE(core::FieldCodec<ui::UiLength>::FromJson(core::Json(12)));

    CHECK(*core::FieldCodec<ui::UiLength>::ToJson(ui::UiLength::Auto()).AsString() == "auto");
    CHECK(*core::FieldCodec<ui::UiLength>::ToJson(ui::UiLength::Px(12.5f)).AsString() == "12.5px");
    CHECK(*core::FieldCodec<ui::UiLength>::ToJson(ui::UiLength::Percent(50.0f)).AsString() == "50%");
}

TEST_CASE("Node JSON keys come from the C++ names and lengths patch as UiLength strings", "[ui]") {
    ui::NodeComponent Node{};
    core::Json Patch = core::Json::MakeObject();
    Patch["width"] = std::string("25%");
    Patch["padding_left"] = std::string("8px");
    Patch["border_top_pixels"] = 2.0;
    Patch["flex_direction"] = std::string("Column");
    Patch["flex_grow_factor"] = 1.0;
    REQUIRE(ui::NodeComponent::DescribeType().PatchFromJson(&Node, Patch, core::FieldFilter::All));
    CHECK(Node.Width == ui::UiLength::Percent(25.0f));
    CHECK(Node.Padding.Left == ui::UiLength::Px(8.0f));
    CHECK(Node.Border.TopPixels == 2.0f);
    CHECK(Node.FlexDirection == ui::UiFlexDirection::Column);
    CHECK(Node.FlexGrowFactor == 1.0f);

    core::Json Negative = core::Json::MakeObject();
    Negative["flex_grow_factor"] = -1.0;
    CHECK_FALSE(ui::NodeComponent::DescribeType().PatchFromJson(&Node, Negative, core::FieldFilter::All));
}

TEST_CASE("UI layout: a padded column with a fixed child and a growing child", "[ui]") {
    UiTestWorld Test;
    const world::EntityId Root = Test.Spawn(FullScreenColumn(10.0f));
    ui::NodeComponent Fixed{};
    Fixed.Height = ui::UiLength::Px(200.0f);
    const world::EntityId Top = Test.Spawn(Fixed, Root);
    ui::NodeComponent Grow{};
    Grow.FlexGrowFactor = 1.0f;
    const world::EntityId Rest = Test.Spawn(Grow, Root);

    Test.Update(1920, 1080);
    CheckBox(Test.Placed(Root), 0.0f, 0.0f, 1920.0f, 1080.0f);
    CheckBox(Test.Placed(Top), 10.0f, 10.0f, 1900.0f, 200.0f);
    CheckBox(Test.Placed(Rest), 10.0f, 210.0f, 1900.0f, 860.0f);
    CHECK(Test.Placed(Root).PaddingPixels == core::Vec4{10.0f});

    Test.Update(960, 540);
    CheckBox(Test.Placed(Top), 5.0f, 5.0f, 950.0f, 100.0f);
    CheckBox(Test.Placed(Rest), 5.0f, 105.0f, 950.0f, 430.0f);
}

TEST_CASE("UI layout: percentages, a row, gaps and an absolute child", "[ui]") {
    UiTestWorld Test;
    ui::NodeComponent RootNode = FullScreenColumn(0.0f);
    RootNode.FlexDirection = ui::UiFlexDirection::Row;
    RootNode.ColumnGap = ui::UiLength::Px(20.0f);
    const world::EntityId Root = Test.Spawn(RootNode);
    ui::NodeComponent Quarter{};
    Quarter.Width = ui::UiLength::Percent(25.0f);
    const world::EntityId Left = Test.Spawn(Quarter, Root);
    ui::NodeComponent Rest{};
    Rest.FlexGrowFactor = 1.0f;
    const world::EntityId Right = Test.Spawn(Rest, Root);
    ui::NodeComponent Pinned{};
    Pinned.PositionType = ui::UiPositionType::Absolute;
    Pinned.Left = ui::UiLength::Px(100.0f);
    Pinned.Top = ui::UiLength::Px(50.0f);
    Pinned.Width = ui::UiLength::Px(10.0f);
    Pinned.Height = ui::UiLength::Px(10.0f);
    const world::EntityId Floating = Test.Spawn(Pinned, Right);

    Test.Update(1920, 1080);
    CheckBox(Test.Placed(Left), 0.0f, 0.0f, 480.0f, 1080.0f);
    CheckBox(Test.Placed(Right), 500.0f, 0.0f, 1420.0f, 1080.0f);
    CheckBox(Test.Placed(Floating), 600.0f, 50.0f, 10.0f, 10.0f);
}

TEST_CASE("UiScale fits the reference resolution into any display and multiplies the user's UI size", "[ui]") {
    UiTestWorld Test;
    ui::NodeComponent Box{};
    Box.Width = ui::UiLength::Px(100.0f);
    Box.Height = ui::UiLength::Px(100.0f);
    const world::EntityId Square = Test.Spawn(Box);

    struct ScaleCase {
        u32 Width = 0;
        u32 Height = 0;
        f32 Factor = 1.0f;
    };
    for (const ScaleCase& Case : {
             ScaleCase{.Width = 1920, .Height = 1080, .Factor = 1.0f},
             ScaleCase{.Width = 2560, .Height = 1080, .Factor = 1.0f},
             ScaleCase{.Width = 1440, .Height = 1080, .Factor = 0.75f},
             ScaleCase{.Width = 1080, .Height = 1920, .Factor = 0.5625f},
         }) {
        INFO(Case.Width << "x" << Case.Height);
        Test.Update(Case.Width, Case.Height);
        CHECK(Test.Entities().TryGetResource<ui::UiScale>()->Factor == Approx(Case.Factor));
        CHECK(Test.Placed(Square).SizePixels.x == Approx(std::round(100.0f * Case.Factor)));
    }

    Test.Entities().TryGetResource<ui::UiScale>()->UserScale = 2.0f;
    Test.Update(1920, 1080);
    CHECK(Test.Placed(Square).SizePixels.x == Approx(200.0f));
}

TEST_CASE("UI roots sit inside the safe area", "[ui]") {
    UiTestWorld Test;
    const world::EntityId Root = Test.Spawn(FullScreenColumn(0.0f));
    Test.Update(
        1920,
        1080,
        ui::UiSafeArea{.LeftPixels = 40.0f, .TopPixels = 30.0f, .RightPixels = 20.0f, .BottomPixels = 10.0f}
    );
    CheckBox(Test.Placed(Root), 40.0f, 30.0f, 1860.0f, 1040.0f);
}

TEST_CASE("UI draw list: shown nodes with a color, in ZIndex order, hidden and undisplayed ones skipped", "[ui]") {
    UiTestWorld Test;
    world::World& Entities = Test.Entities();
    const world::EntityId Root = Test.Spawn(FullScreenColumn(0.0f));
    ui::NodeComponent Box{};
    Box.Height = ui::UiLength::Px(100.0f);
    Box.Border = {.LeftPixels = 4.0f, .RightPixels = 4.0f, .TopPixels = 4.0f, .BottomPixels = 4.0f};
    Box.BorderRadiusPixels = core::Vec4{8.0f};
    const world::EntityId Upper = Test.Spawn(Box, Root);
    const world::EntityId Lower = Test.Spawn(Box, Root);
    const core::StringId RedBlue = test::AddPanelStyle(
        Test.Ui,
        "red_blue",
        core::Vec4{1.0f, 0.0f, 0.0f, 1.0f},
        core::Vec4{0.0f, 0.0f, 1.0f, 1.0f}
    );
    const core::StringId Green = test::AddPanelStyle(Test.Ui, "green", core::Vec4{0.0f, 1.0f, 0.0f, 0.5f});
    Entities.AddOrReplace<ui::PanelComponent>(Upper, ui::PanelComponent{.Style = RedBlue});
    Entities.AddOrReplace<ui::PanelComponent>(Lower, ui::PanelComponent{.Style = Green});
    Entities.AddOrReplace<ui::ZIndexComponent>(Upper, ui::ZIndexComponent{.Value = 1});

    Test.Update(1920, 1080);
    const core::UiDrawList& List = Test.Ui.GetDrawList();
    REQUIRE(List.Commands.size() == 2u);
    CHECK(List.DisplayWidth == 1920u);
    CHECK(List.Commands[0].Kind == core::UiShapeKind::Rect);
    CHECK(List.Vertices[0].ColorRgba8 == 0x8000FF00u);
    const core::UiDrawCommand& Drawn = List.Commands[1];
    CHECK(Drawn.Rect.Min == core::Vec2{0.0f, 0.0f});
    CHECK(Drawn.Rect.Size == core::Vec2{1920.0f, 100.0f});
    CHECK(Drawn.Rect.BorderWidth == 4.0f);
    CHECK(Drawn.Rect.BorderColorRgba8 == 0xFFFF0000u);
    CHECK(Drawn.Rect.CornerRadii == core::Vec4{8.0f});
    CHECK(List.Vertices[4].ColorRgba8 == 0xFF0000FFu);
    CHECK(Test.Placed(Root).StackIndex == 0u);
    CHECK(Test.Placed(Lower).StackIndex == 1u);
    CHECK(Test.Placed(Upper).StackIndex == 2u);

    Entities.AddOrReplace<world::VisibilityComponent>(
        Upper,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    Test.Update(1920, 1080);
    CHECK(Test.Ui.GetDrawList().Commands.size() == 1u);
    CHECK_FALSE(Test.Placed(Upper).Shown);
    CHECK(Test.Placed(Lower).PositionPixels.y == Approx(100.0f));

    ui::NodeComponent Gone = Box;
    Gone.Display = ui::UiDisplay::None;
    Entities.AddOrReplace<ui::NodeComponent>(Upper, Gone);
    Test.Update(1920, 1080);
    CHECK(Test.Placed(Lower).PositionPixels.y == Approx(0.0f));
}

TEST_CASE("UI visibility: a Visible child of a hidden parent still draws, Display None hides it", "[ui]") {
    UiTestWorld Test;
    world::World& Entities = Test.Entities();
    const world::EntityId Root = Test.Spawn(FullScreenColumn(0.0f));
    ui::NodeComponent Box{};
    Box.Height = ui::UiLength::Px(50.0f);
    const world::EntityId Parent = Test.Spawn(Box, Root);
    const world::EntityId Inherits = Test.Spawn(Box, Parent);
    const world::EntityId Shows = Test.Spawn(Box, Parent);
    Entities.AddOrReplace<world::VisibilityComponent>(
        Parent,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    Entities.AddOrReplace<world::VisibilityComponent>(
        Shows,
        world::VisibilityComponent{.Value = world::Visibility::Visible}
    );
    const core::StringId White = test::AddPanelStyle(Test.Ui, "white", core::Vec4{1.0f});
    Entities.AddOrReplace<ui::PanelComponent>(Shows, ui::PanelComponent{.Style = White});
    Entities.AddOrReplace<ui::PanelComponent>(Inherits, ui::PanelComponent{.Style = White});

    Test.Update(1920, 1080);
    CHECK_FALSE(Test.Placed(Parent).Shown);
    CHECK_FALSE(Test.Placed(Inherits).Shown);
    CHECK(Test.Placed(Shows).Shown);
    CHECK(Test.Ui.GetDrawList().Commands.size() == 1u);

    ui::NodeComponent Gone = Box;
    Gone.Display = ui::UiDisplay::None;
    Entities.AddOrReplace<ui::NodeComponent>(Parent, Gone);
    Test.Update(1920, 1080);
    CHECK_FALSE(Test.Placed(Shows).Shown);
    CHECK(Test.Ui.GetDrawList().Commands.empty());
}

TEST_CASE("Sibling draw order never changes the next layout and follows live ZIndex edits", "[ui][layout]") {
    UiTestWorld Test;
    const world::EntityId Root = Test.Spawn(FullScreenColumn(0.0f));
    ui::NodeComponent Box{};
    Box.Height = ui::UiLength::Px(40.0f);
    const world::EntityId First = Test.Spawn(Box, Root);
    const world::EntityId Second = Test.Spawn(Box, Root);
    Test.Entities().AddOrReplace<ui::ZIndexComponent>(First, ui::ZIndexComponent{.Value = 1});
    Test.Update(1920, 1080);
    CHECK(Test.Placed(First).StackIndex > Test.Placed(Second).StackIndex);
    Test.Entities().Get<ui::ZIndexComponent>(First).Value = 0;
    Test.Update(1920, 1080);
    CHECK(Test.Placed(First).StackIndex < Test.Placed(Second).StackIndex);
    CHECK(Test.Placed(First).PositionPixels.y == Approx(0.0f));
    CHECK(Test.Placed(Second).PositionPixels.y == Approx(40.0f));
}

TEST_CASE("UI layout follows despawns and new parents", "[ui]") {
    UiTestWorld Test;
    world::World& Entities = Test.Entities();
    const world::EntityId Root = Test.Spawn(FullScreenColumn(0.0f));
    ui::NodeComponent Box{};
    Box.Height = ui::UiLength::Px(100.0f);
    const world::EntityId First = Test.Spawn(Box, Root);
    const world::EntityId Second = Test.Spawn(Box, Root);
    ui::NodeComponent Side = Box;
    Side.PositionType = ui::UiPositionType::Absolute;
    Side.Left = ui::UiLength::Px(500.0f);
    Side.Top = ui::UiLength::Px(500.0f);
    Side.Width = ui::UiLength::Px(300.0f);
    Side.FlexDirection = ui::UiFlexDirection::Column;
    const world::EntityId Panel = Test.Spawn(Side, Root);
    Test.Update(1920, 1080);
    CHECK(Test.Placed(Second).PositionPixels.y == Approx(100.0f));
    CHECK(Test.Ui.Inspect()["layout_nodes"] == 4u);

    REQUIRE(Entities.IsAlive(First));
    Entities.Despawn(First);
    Test.Update(1920, 1080);
    CHECK(Test.Placed(Second).PositionPixels.y == Approx(0.0f));
    CHECK(Test.Ui.Inspect()["layout_nodes"] == 3u);

    Entities.AddOrReplace<world::ChildOfComponent>(Second, world::ChildOfComponent{.Parent = Entities.MakeRef(Panel)});
    Test.Update(1920, 1080);
    CheckBox(Test.Placed(Second), 500.0f, 500.0f, 300.0f, 100.0f);

    Entities.Remove<world::ChildOfComponent>(Second);
    Test.Update(1920, 1080);
    CHECK(Test.Placed(Second).PositionPixels == core::Vec2{0.0f, 0.0f});

    REQUIRE(Entities.IsAlive(Root));
    Entities.Despawn(Root);
    Test.Update(1920, 1080);
    CHECK(Test.Ui.Inspect()["layout_nodes"] == 1u);
}

TEST_CASE("UI components need a Node", "[ui]") {
    UiTestWorld Test;
    world::World& Entities = Test.Entities();
    const world::EntityId Loose = Entities.Spawn();
    Entities.AddOrReplace<ui::PanelComponent>(Loose, ui::PanelComponent{});
    CHECK_FALSE(Entities.FindComponentRuleErrors(Loose).empty());
    Entities.AddOrReplace<ui::NodeComponent>(Loose, ui::NodeComponent{});
    CHECK(Entities.FindComponentRuleErrors(Loose).empty());
}

TEST_CASE("The UI world and the game World share no components, resources or entities", "[ui][world]") {
    UiTestWorld Test;
    world::World Game;
    CHECK(Test.Entities().FindPoolByName("Node") != nullptr);
    CHECK(Game.FindPoolByName("Node") == nullptr);
    CHECK_FALSE(Game.HasResource<ui::UiScale>());

    Game.SetResource(ui::UiScale{.UserScale = 3.0f});
    Test.Update(1920, 1080);
    CHECK(Test.Entities().TryGetResource<ui::UiScale>()->UserScale == 1.0f);
    const world::EntityId GameEntity = Game.Spawn();
    Game.AddOrReplace<ui::NodeComponent>(GameEntity, ui::NodeComponent{.Width = ui::UiLength::Px(7.0f)});
    CHECK(Test.Entities().GetAliveEntityCount() == 0u);
    CHECK(Game.Get<ui::NodeComponent>(GameEntity).Width == ui::UiLength::Px(7.0f));

    UiTestWorld Other;
    ui::NodeComponent Box{};
    Box.Width = ui::UiLength::Px(100.0f);
    const world::EntityId Mine = Test.Spawn(Box);
    const world::EntityId Theirs = Other.Spawn(Box);
    Test.Update(1920, 1080);
    Other.Update(960, 540);
    CHECK(Test.Placed(Mine).SizePixels.x == Approx(100.0f));
    CHECK(Other.Placed(Theirs).SizePixels.x == Approx(50.0f));
    CHECK(Game.TryGet<ui::NodeRuntimeComponent>(GameEntity) == nullptr);
}

TEST_CASE("The UI clock advances every frame and Inspect reports the UI", "[ui]") {
    UiTestWorld Test;
    Test.Update(1920, 1080);
    Test.Update(1920, 1080);
    const ui::UiTime* Time = Test.Entities().TryGetResource<ui::UiTime>();
    CHECK(Time->Frame == 2u);
    CHECK(Time->ElapsedSec == Approx(2.0 / 60.0));
    const core::Json Report = Test.Ui.Inspect();
    CHECK(Report["frame"] == 2u);
    CHECK(test::ValueOf(Report["scale_factor"].AsF64()) == Approx(1.0));
    CHECK(Report["systems"].IsObject());
}

TEST_CASE("A runtime without graphics lays out its screens and takes their input", "[ui][runtime]") {
    const test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-ui-headless")));
    CHECK_FALSE(Engine.IsGraphicsActive());
    ui::UiWorld* const Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    const core::Result<core::Json> Screen = core::Json::Parse(
        R"({"schema_version": 5, "screen": "headless_box", "entities": [
            {"name": "Box", "components": {"Node": {"width": "200px", "height": "100px"}}}]})"
    );
    REQUIRE(Screen);
    REQUIRE(Ui->LoadScreen("engine://ui/headless_box.ui.json", *Screen));
    REQUIRE(Engine.StepFrame());
    const std::optional<ui::UiNodeRect> Box = Ui->FindNodeRect("Box");
    REQUIRE(Box.has_value());
    CHECK(Box->SizePixels.x > 0.0f);
    CHECK(Engine.Inspect().Contains("ui"));
    Engine.Shutdown();
}
