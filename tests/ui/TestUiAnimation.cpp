// UiAnimation: keyframes that move, scale, turn and fade a Node on the UI clock, on top of its UiTransform and
// UiOpacity. Acceptance tests for keyframe UI clips, reviewed by the owner before any engine change; the task is done
// when these pass unchanged.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>

#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ClipTestWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    world::EntityId Root;

    ClipTestWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        ui::NodeComponent RootNode{};
        RootNode.Width = ui::UiLength::Percent(100.0f);
        RootNode.Height = ui::UiLength::Percent(100.0f);
        RootNode.Padding.Left = ui::UiLength::Px(100.0f);
        RootNode.Padding.Top = ui::UiLength::Px(100.0f);
        RootNode.AlignItems = ui::UiAlignItems::FlexStart;
        Root = Spawn(RootNode, {});
    }

    world::World& Entities() {
        return Ui.GetWorld();
    }

    world::EntityId Spawn(const ui::NodeComponent& Node, world::EntityId Parent) {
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

    // A 100 x 100 px Node whose center sits at (150, 150) with no transform.
    world::EntityId SpawnBox() {
        ui::NodeComponent Node{};
        Node.Width = ui::UiLength::Px(100.0f);
        Node.Height = ui::UiLength::Px(100.0f);
        Node.FlexShrinkFactor = 0.0f;
        return Spawn(Node, Root);
    }

    void Update(f64 DeltaSec) {
        REQUIRE(
            Ui.Update(ui::UiFrameOptions{.DeltaSec = DeltaSec, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080})
        );
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }

    void AddClip(world::EntityId Entity, const char* ClipJson) {
        const core::Result<core::Json> Components = core::Json::Parse(ClipJson);
        REQUIRE(Components.has_value());
        REQUIRE(Entities().ApplyEntityComponentsJson(Entity, test::ValueOf(Components), core::FieldFilter::All));
    }
};

bool Near(core::Vec2 Value, core::Vec2 Expected) {
    return std::abs(Value.x - Expected.x) < 1e-3f && std::abs(Value.y - Expected.y) < 1e-3f;
}

bool Near(f32 Value, f32 Expected) {
    return std::abs(Value - Expected) < 1e-3f;
}

}  // namespace

TEST_CASE("A UiAnimation moves a Node between its keys on the UI clock and holds the last key", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "translation_pixels": [0, 0]},
                                {"time_sec": 1, "translation_pixels": [100, 0], "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{150.0f, 150.0f}));
    Test.Update(0.5);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{200.0f, 150.0f}));
    Test.Update(0.5);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{250.0f, 150.0f}));
    Test.Update(10.0);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{250.0f, 150.0f}));
}

TEST_CASE("A looping UiAnimation without autoplay holds its last key until its play count changes", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"autoplay": false, "loop": true,
                       "keys": [{"time_sec": 0, "translation_pixels": [0, 0]},
                                {"time_sec": 1, "translation_pixels": [100, 0], "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    Test.Update(0.25);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{250.0f, 150.0f}));
    Test.AddClip(Node, R"({"UiAnimation": {"replay_trigger": 1}})");
    Test.Update(0.0);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{150.0f, 150.0f}));
    Test.Update(1.25);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{175.0f, 150.0f}));
}

TEST_CASE("The easing of a UiAnimation key shapes the move to the next key", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "translation_pixels": [0, 0], "easing": "EaseIn"},
                                {"time_sec": 1, "translation_pixels": [100, 0]},
                                {"time_sec": 2, "translation_pixels": [0, 0]}]}})"
    );
    Test.Update(0.0);
    Test.Update(0.5);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{175.0f, 150.0f}));
    Test.Update(1.0);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{200.0f, 150.0f}));
}

TEST_CASE("A UiAnimation scales, turns and fades a Node and its children", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "scale": [1, 1], "rotation": 0, "opacity": 1},
                                {"time_sec": 1, "scale": [2, 2], "rotation": 90, "opacity": 0, "easing": "Linear"}]}})"
    );
    ui::NodeComponent ChildNode{};
    ChildNode.Width = ui::UiLength::Px(10.0f);
    ChildNode.Height = ui::UiLength::Px(10.0f);
    const world::EntityId Child = Test.Spawn(ChildNode, Node);
    Test.Update(0.0);
    Test.Update(0.5);
    CHECK(Near(Test.Placed(Node).DrawScale, core::Vec2{1.5f, 1.5f}));
    CHECK(Near(Test.Placed(Node).DrawRotation.Value, core::ToRadians(core::Degrees{45.0f}).Value));
    CHECK(Near(Test.Placed(Node).DrawOpacity, 0.5f));
    CHECK(Near(Test.Placed(Child).DrawScale, core::Vec2{1.5f, 1.5f}));
    CHECK(Near(Test.Placed(Child).DrawOpacity, 0.5f));
}

TEST_CASE("A UiAnimation adds to the Node's UiTransform and multiplies its UiOpacity", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.Entities().AddOrReplace<ui::UiTransformComponent>(
        Node,
        ui::UiTransformComponent{.TranslationPixels = core::Vec2{0.0f, 50.0f}}
    );
    Test.Entities().AddOrReplace<ui::UiOpacityComponent>(Node, ui::UiOpacityComponent{.Value = 0.5f});
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "translation_pixels": [0, 0], "opacity": 1},
                                {"time_sec": 1, "translation_pixels": [100, 0], "opacity": 0, "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    Test.Update(0.5);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{200.0f, 200.0f}));
    CHECK(Near(Test.Placed(Node).DrawOpacity, 0.25f));
}

TEST_CASE("A looping UiAnimation starts over after its last key", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"loop": true,
                       "keys": [{"time_sec": 0, "translation_pixels": [0, 0]},
                                {"time_sec": 1, "translation_pixels": [100, 0], "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    Test.Update(1.25);
    CHECK(Near(Test.Placed(Node).DrawCenterPixels, core::Vec2{175.0f, 150.0f}));
}

TEST_CASE("A UiAnimation eases a Node's colors in place of its style's", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    const core::StringId Red = test::AddPanelStyle(Test.Ui, "red", core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    Test.Entities().AddOrReplace<ui::PanelComponent>(Node, ui::PanelComponent{.Style = Red});
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "fill_color": [1, 0, 0, 1], "border_color": [0, 0, 0, 1],
                                 "text_color": [1, 1, 1, 1]},
                                {"time_sec": 1, "fill_color": [0, 0, 1, 1], "border_color": [1, 1, 1, 1],
                                 "text_color": [0, 0, 0, 1], "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    Test.Update(0.5);
    const auto* Shown = Test.Entities().TryGet<ui::UiAnimationRuntimeComponent>(Node);
    REQUIRE(Shown != nullptr);
    REQUIRE(Shown->FillColor.has_value());
    REQUIRE(Shown->BorderColor.has_value());
    REQUIRE(Shown->TextColor.has_value());
    const core::Vec4 Fill = Shown->FillColor.value_or(core::Vec4{0.0f});
    CHECK(Near(Fill.r, 0.5f));
    CHECK(Near(Fill.b, 0.5f));
    CHECK(Near(test::ValueOf(Shown->BorderColor).g, 0.5f));
    CHECK(Near(test::ValueOf(Shown->TextColor).g, 0.5f));
    const core::UiDrawList& Drawn = Test.Ui.GetDrawList();
    REQUIRE(Drawn.Commands.size() == 1u);
    const u32 Color = Drawn.Vertices[static_cast<u32>(Drawn.Commands[0].VertexOffset)].ColorRgba8;
    CHECK((Color & 0xFFu) == 128u);
    CHECK(((Color >> 16u) & 0xFFu) == 128u);
}

TEST_CASE("A UiAnimation key that leaves a color out keeps the color of the key before it", "[ui][clip]") {
    ClipTestWorld Test;
    const world::EntityId Node = Test.SpawnBox();
    Test.AddClip(
        Node,
        R"({"UiAnimation": {"keys": [{"time_sec": 0, "fill_color": [1, 0, 0, 1]},
                                {"time_sec": 1, "scale": [2, 2], "easing": "Linear"},
                                {"time_sec": 2, "fill_color": [0, 0, 1, 1], "easing": "Linear"}]}})"
    );
    Test.Update(0.0);
    Test.Update(1.0);
    const auto* Shown = Test.Entities().TryGet<ui::UiAnimationRuntimeComponent>(Node);
    REQUIRE(Shown != nullptr);
    REQUIRE(Shown->FillColor.has_value());
    CHECK(Near(test::ValueOf(Shown->FillColor).r, 1.0f));
    Test.Update(0.5);
    REQUIRE(Shown->FillColor.has_value());
    const core::Vec4 Fill = Shown->FillColor.value_or(core::Vec4{0.0f});
    CHECK(Near(Fill.r, 0.5f));
    CHECK(Near(Fill.b, 0.5f));
    CHECK_FALSE(Shown->TextColor.has_value());
    CHECK(Test.Ui.GetDrawList().Commands.size() == 1u);
}
