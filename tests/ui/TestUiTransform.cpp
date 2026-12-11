// UiTransform, UiOpacity and UiTransition: nodes move, scale, turn and fade after layout, children with them, and
// changes ease on the UI clock.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>

#include "TestUiFiles.h"
#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct TransformTestWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    TransformTestWorld() {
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

    void Update(f64 DeltaSec = 1.0 / 60.0) {
        REQUIRE(
            Ui.Update(ui::UiFrameOptions{.DeltaSec = DeltaSec, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080})
        );
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }

    const ui::UiTransitionValues& Shown(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::UiTransitionRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return Found->Shown;
    }

    const core::UiDrawList& Drawn() {
        return Ui.GetDrawList();
    }
};

ui::NodeComponent Box(f32 WidthPixels, f32 HeightPixels) {
    ui::NodeComponent Node{};
    Node.Width = ui::UiLength::Px(WidthPixels);
    Node.Height = ui::UiLength::Px(HeightPixels);
    Node.FlexShrinkFactor = 0.0f;
    return Node;
}

// A full-screen root with 100 pixels of padding; its children start at (100, 100).
world::EntityId SpawnRoot(TransformTestWorld& Test) {
    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    Root.Padding.Left = ui::UiLength::Px(100.0f);
    Root.Padding.Top = ui::UiLength::Px(100.0f);
    Root.AlignItems = ui::UiAlignItems::FlexStart;
    return Test.Spawn(Root);
}

bool Near(core::Vec2 Value, core::Vec2 Expected) {
    return std::abs(Value.x - Expected.x) < 1e-3f && std::abs(Value.y - Expected.y) < 1e-3f;
}

bool Near(f32 Value, f32 Expected) {
    return std::abs(Value - Expected) < 1e-3f;
}

}  // namespace

TEST_CASE("A UiTransform moves, scales and turns a Node and its children after layout", "[ui][transform]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    // A 200x100 parent at (100, 100), center (200, 150); a 50x50 child at its top-left, center (125, 125).
    const world::EntityId Parent = Test.Spawn(Box(200.0f, 100.0f), Root);
    const world::EntityId Child = Test.Spawn(Box(50.0f, 50.0f), Parent);
    Test.Entities().AddOrReplace<ui::UiTransformComponent>(
        Parent,
        ui::UiTransformComponent{
            .TranslationPixels = core::Vec2{50.0f, 0.0f},
            .Scale = core::Vec2{2.0f, 2.0f},
            .Rotation = core::Degrees{90.0f},
        }
    );
    Test.Update();

    // Layout is untouched.
    CHECK(Test.Placed(Parent).PositionPixels == core::Vec2{100.0f, 100.0f});
    CHECK(Test.Placed(Child).PositionPixels == core::Vec2{100.0f, 100.0f});
    CHECK(Near(Test.Placed(Parent).DrawCenterPixels, core::Vec2{250.0f, 150.0f}));
    CHECK(Test.Placed(Parent).DrawScale == core::Vec2{2.0f, 2.0f});
    // The child sat 75 left and 25 above the parent's center: twice as far, turned a quarter clockwise, it is 50
    // right and 150 above the parent's new center.
    CHECK(Near(Test.Placed(Child).DrawCenterPixels, core::Vec2{300.0f, 0.0f}));
    CHECK(Test.Placed(Child).DrawScale == core::Vec2{2.0f, 2.0f});
    CHECK(Near(Test.Placed(Child).DrawRotation.Value, core::ToRadians(core::Degrees{90.0f}).Value));

    // Without a transform everything draws where layout put it.
    REQUIRE(Test.Entities().Remove<ui::UiTransformComponent>(Parent));
    Test.Update();
    CHECK(Near(Test.Placed(Child).DrawCenterPixels, core::Vec2{125.0f, 125.0f}));
    CHECK(Test.Placed(Child).DrawRotation.Value == 0.0f);
}

TEST_CASE("A turned panel draws its rectangle scaled about its new center with the turn", "[ui][transform]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    const world::EntityId Panel = Test.Spawn(Box(200.0f, 100.0f), Root);
    const core::StringId Red = test::AddPanelStyle(Test.Ui, "red", core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    Test.Entities().AddOrReplace<ui::PanelComponent>(Panel, ui::PanelComponent{.Style = Red});
    Test.Entities().AddOrReplace<ui::UiTransformComponent>(
        Panel,
        ui::UiTransformComponent{.Scale = core::Vec2{0.5f, 0.5f}, .Rotation = core::Degrees{45.0f}}
    );
    Test.Update();

    REQUIRE(Test.Drawn().Commands.size() == 1u);
    const core::UiRect& Rect = Test.Drawn().Commands[0].Rect;
    CHECK(Near(Rect.Min, core::Vec2{150.0f, 125.0f}));
    CHECK(Near(Rect.Size, core::Vec2{100.0f, 50.0f}));
    CHECK(Near(Rect.Rotation.Value, core::ToRadians(core::Degrees{45.0f}).Value));
}

TEST_CASE("UiOpacity multiplies down the tree and a transparent Node draws nothing", "[ui][transform]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    const core::StringId White = test::AddPanelStyle(Test.Ui, "white", core::Vec4{1.0f});
    const world::EntityId Parent = Test.Spawn(Box(200.0f, 100.0f), Root);
    const world::EntityId Child = Test.Spawn(Box(50.0f, 50.0f), Parent);
    Test.Entities().AddOrReplace<ui::PanelComponent>(Child, ui::PanelComponent{.Style = White});
    Test.Entities().AddOrReplace<ui::UiOpacityComponent>(Parent, ui::UiOpacityComponent{.Value = 0.5f});
    Test.Entities().AddOrReplace<ui::UiOpacityComponent>(Child, ui::UiOpacityComponent{.Value = 0.5f});
    Test.Update();

    CHECK(Test.Placed(Child).DrawOpacity == 0.25f);
    REQUIRE(Test.Drawn().Commands.size() == 1u);
    const u32 FirstVertex = static_cast<u32>(Test.Drawn().Commands[0].VertexOffset);
    CHECK(Test.Drawn().Vertices[FirstVertex].ColorRgba8 >> 24u == 64u);

    Test.Entities().TryGet<ui::UiOpacityComponent>(Parent)->Value = 0.0f;
    Test.Update();
    CHECK(Test.Drawn().Commands.empty());
}

TEST_CASE("A UiTransition eases a new opacity and transform on the UI clock", "[ui][transform][transition]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    const world::EntityId Node = Test.Spawn(Box(100.0f, 100.0f), Root);
    Test.Entities().AddOrReplace<ui::UiOpacityComponent>(Node, ui::UiOpacityComponent{.Value = 1.0f});
    Test.Entities().AddOrReplace<ui::UiTransformComponent>(Node, ui::UiTransformComponent{});
    Test.Entities().AddOrReplace<ui::UiTransitionComponent>(
        Node,
        ui::UiTransitionComponent{.DurationSec = 1.0f, .Easing = ui::UiEasing::Linear}
    );
    // The first frame shows the values at once.
    Test.Update();
    CHECK(Test.Shown(Node).Opacity == 1.0f);

    Test.Entities().TryGet<ui::UiOpacityComponent>(Node)->Value = 0.0f;
    Test.Entities().TryGet<ui::UiTransformComponent>(Node)->TranslationPixels = core::Vec2{100.0f, 0.0f};
    // The change starts easing on the frame that sees it.
    Test.Update(0.5);
    CHECK(Test.Shown(Node).Opacity == 1.0f);
    Test.Update(0.5);
    CHECK(Near(Test.Shown(Node).Opacity, 0.5f));
    CHECK(Near(Test.Shown(Node).TranslationPixels, core::Vec2{50.0f, 0.0f}));
    CHECK(Near(Test.Placed(Node).DrawOpacity, 0.5f));
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{200.0f, 150.0f}));

    // A new target midway eases on from what shows.
    Test.Entities().TryGet<ui::UiOpacityComponent>(Node)->Value = 1.0f;
    Test.Update(0.0);
    Test.Update(0.5);
    CHECK(Near(Test.Shown(Node).Opacity, 0.75f));
    Test.Update(10.0);
    CHECK(Test.Shown(Node).Opacity == 1.0f);
    CHECK(Near(Test.Shown(Node).TranslationPixels, core::Vec2{100.0f, 0.0f}));
}

TEST_CASE("A UiTransition eases style colors, fading a color the new style lacks", "[ui][transform][transition]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    const world::EntityId Node = Test.Spawn(Box(100.0f, 100.0f), Root);
    const core::StringId Red = test::AddPanelStyle(Test.Ui, "red", core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    const core::StringId Blue = test::AddPanelStyle(Test.Ui, "blue", core::Vec4{0.0f, 0.0f, 1.0f, 1.0f});
    const core::StringId Bare = test::AddPanelStyle(Test.Ui, "bare", std::nullopt);
    Test.Entities().AddOrReplace<ui::PanelComponent>(Node, ui::PanelComponent{.Style = Red});
    Test.Entities().AddOrReplace<ui::UiTransitionComponent>(
        Node,
        ui::UiTransitionComponent{.DurationSec = 1.0f, .Easing = ui::UiEasing::Linear}
    );
    Test.Update();
    CHECK(Test.Shown(Node).FillColor == core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});

    Test.Entities().TryGet<ui::PanelComponent>(Node)->Style = Blue;
    Test.Update(0.0);
    Test.Update(0.5);
    CHECK(Near(Test.Shown(Node).FillColor.r, 0.5f));
    CHECK(Near(Test.Shown(Node).FillColor.b, 0.5f));
    CHECK(Test.Drawn().Commands.size() == 1u);

    Test.Update(1.0);
    Test.Entities().TryGet<ui::PanelComponent>(Node)->Style = Bare;
    Test.Update(0.0);
    Test.Update(0.5);
    // Blue fading out, not turning black.
    CHECK(Near(Test.Shown(Node).FillColor.b, 1.0f));
    CHECK(Near(Test.Shown(Node).FillColor.a, 0.5f));
    Test.Update(1.0);
    CHECK(Test.Shown(Node).FillColor.a == 0.0f);
    CHECK(Test.Drawn().Commands.empty());
}

TEST_CASE("Easing curves start at 0, end at 1 and differ in between", "[ui][transform][transition]") {
    TransformTestWorld Test;
    const world::EntityId Root = SpawnRoot(Test);
    const auto ShownAtHalf = [&](ui::UiEasing Easing) {
        const world::EntityId Node = Test.Spawn(Box(10.0f, 10.0f), Root);
        Test.Entities().AddOrReplace<ui::UiOpacityComponent>(Node, ui::UiOpacityComponent{.Value = 0.0f});
        Test.Entities().AddOrReplace<ui::UiTransitionComponent>(
            Node,
            ui::UiTransitionComponent{.DurationSec = 1.0f, .Easing = Easing}
        );
        Test.Update(0.0);
        Test.Entities().TryGet<ui::UiOpacityComponent>(Node)->Value = 1.0f;
        Test.Update(0.0);
        Test.Update(0.5);
        return Test.Shown(Node).Opacity;
    };
    CHECK(Near(ShownAtHalf(ui::UiEasing::Linear), 0.5f));
    CHECK(Near(ShownAtHalf(ui::UiEasing::EaseIn), 0.25f));
    CHECK(Near(ShownAtHalf(ui::UiEasing::EaseOut), 0.75f));
    CHECK(Near(ShownAtHalf(ui::UiEasing::EaseInOut), 0.5f));
}

TEST_CASE("UiTransform, UiOpacity and UiTransition read from screen JSON", "[ui][transform]") {
    TransformTestWorld Test;
    const world::EntityId Node = Test.Spawn(Box(10.0f, 10.0f));
    const std::optional<core::Json> Components = core::Json::Parse(
        R"({"UiTransform": {"translation_pixels": [4, 5], "scale": [2, 3], "rotation": 30},
            "UiOpacity": {"value": 0.25},
            "UiTransition": {"duration_sec": 0.5, "easing": "EaseInOut"}})"
    );
    REQUIRE(Components.has_value());
    REQUIRE(Test.Entities().ApplyEntityComponentsJson(Node, Components.value_or(core::Json())));
    const auto* Transform = Test.Entities().TryGet<ui::UiTransformComponent>(Node);
    REQUIRE(Transform != nullptr);
    CHECK(Transform->TranslationPixels == core::Vec2{4.0f, 5.0f});
    CHECK(Transform->Scale == core::Vec2{2.0f, 3.0f});
    CHECK(Transform->Rotation.Value == 30.0f);
    CHECK(Test.Entities().TryGet<ui::UiOpacityComponent>(Node)->Value == 0.25f);
    CHECK(Test.Entities().TryGet<ui::UiTransitionComponent>(Node)->Easing == ui::UiEasing::EaseInOut);
}
