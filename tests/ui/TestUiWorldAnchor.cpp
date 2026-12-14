// UiWorldAnchor: a Node placed over a point of the game world (a prompt above a door), its position bound from a game
// resource and projected through the camera the runtime gives the UI each frame.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string_view>
#include <utility>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct PromptResource {
    static constexpr std::string_view ResourceName = "Prompt";
    core::WorldPosition64 Position{0.0, 0.0, -5.0};
    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<PromptResource>("Prompt", "Test prompt state")
                                                           .Field("Position", &PromptResource::Position)
                                                           .Field("Open", &PromptResource::Open)
                                                           .Build();
        return Descriptor;
    }
};

// A 100 x 40 prompt anchored to Prompt.position, seen up to 10 m away, with a 20 x 20 icon inside at (10, 10).
constexpr const char* PromptScreen = R"({
  "schema_version": 5,
  "screen": "prompt",
  "entities": [
    {"uuid": "6f6b0c64-0000-4000-8000-0000000000c1", "name": "prompt", "components": {
      "Node": {"position_type": "Absolute", "width": "100px", "height": "40px"},
      "Panel": {"style": "panel"},
      "UiWorldAnchor": {"max_distance_m": 10.0},
      "UiBind": {"bindings": [{"to": "UiWorldAnchor.position", "from": "Prompt.position"}]}}},
    {"uuid": "6f6b0c64-0000-4000-8000-0000000000c2", "name": "icon", "components": {
      "Node": {"position_type": "Absolute", "left": "10px", "top": "10px", "width": "20px", "height": "20px"},
      "Panel": {"style": "button"},
      "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-0000000000c1"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

// A camera at the origin looking down -Z with a 90 degree vertical field of view, on a 1920 x 1080 display.
ui::UiWorldView FrontCamera() {
    const core::Mat4 View =
        glm::lookAtRH(core::Vec3{0.0f, 0.0f, 0.0f}, core::Vec3{0.0f, 0.0f, -1.0f}, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Mat4 Projection = glm::perspectiveRH_ZO(glm::radians(90.0f), 1920.0f / 1080.0f, 0.1f, 1000.0f);
    return ui::UiWorldView{
        .Present = true,
        .CameraPosition = core::WorldPosition64{0.0, 0.0, 0.0},
        .CameraRelativeViewProjection = Projection * View,
    };
}

struct AnchorWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    AnchorWorld() {
        Game.RegisterGameResource<PromptResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        REQUIRE(Ui.LoadScreen("game://ui/prompt.ui.json", Parse(PromptScreen)));
    }

    void Update(const ui::UiWorldView& View) {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{
                .DeltaSec = 1.0 / 60.0,
                .DisplayWidthPixels = 1920,
                .DisplayHeightPixels = 1080,
                .WorldView = View,
            }
        ));
    }

    const ui::NodeRuntimeComponent& Placed(std::string_view Name) {
        const auto* Found = Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Ui.GetWorld().FindEntityByName(Name));
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

}  // namespace

TEST_CASE("A world-anchored node sits over its game point, with its children", "[ui][anchor]") {
    AnchorWorld Test;

    // Straight ahead: the prompt's center is the display's center, and the icon moves with it.
    Test.Update(FrontCamera());
    CHECK(Test.Placed("prompt").Shown);
    CHECK(Test.Placed("prompt").PositionPixels.x == Catch::Approx(910.0f));
    CHECK(Test.Placed("prompt").PositionPixels.y == Catch::Approx(520.0f));
    CHECK(Test.Placed("icon").PositionPixels.x == Catch::Approx(920.0f));
    CHECK(Test.Placed("icon").PositionPixels.y == Catch::Approx(530.0f));
    CHECK(Test.Placed("icon").Shown);

    // Up and to the right in the world is up and to the right on the screen: at 45 degrees up, the top edge.
    Test.Game.TryGetResource<PromptResource>()->Position = core::WorldPosition64{2.0, 5.0, -5.0};
    Test.Update(FrontCamera());
    const core::Vec2 Center = Test.Placed("prompt").PositionPixels + (Test.Placed("prompt").SizePixels * 0.5f);
    CHECK(Center.x > 960.0f);
    CHECK(Center.y == Catch::Approx(0.0f).margin(0.01f));

    // 2 m right at 5 m ahead: x / (depth * aspect * tan 45) = 0.225 of the half width right of the middle.
    Test.Game.TryGetResource<PromptResource>()->Position = core::WorldPosition64{2.0, 0.0, -5.0};
    Test.Update(FrontCamera());
    CHECK(Test.Placed("prompt").PositionPixels.x == Catch::Approx(1176.0f - 50.0f).margin(0.01f));
    CHECK(Test.Placed("prompt").PositionPixels.y == Catch::Approx(520.0f).margin(0.01f));
}

TEST_CASE("A world-anchored node hides behind the camera, past its distance, and without a camera", "[ui][anchor]") {
    AnchorWorld Test;
    PromptResource& Prompt = *Test.Game.TryGetResource<PromptResource>();

    Prompt.Position = core::WorldPosition64{0.0, 0.0, 5.0};
    Test.Update(FrontCamera());
    CHECK_FALSE(Test.Placed("prompt").Shown);
    CHECK_FALSE(Test.Placed("icon").Shown);

    Prompt.Position = core::WorldPosition64{0.0, 0.0, -10.5};
    Test.Update(FrontCamera());
    CHECK_FALSE(Test.Placed("prompt").Shown);
    // Exactly at its distance it still shows; with no distance (0) it shows however far.
    Prompt.Position = core::WorldPosition64{0.0, 0.0, -10.0};
    Test.Update(FrontCamera());
    CHECK(Test.Placed("prompt").Shown);
    Prompt.Position = core::WorldPosition64{0.0, 0.0, -500.0};
    Test.Ui.GetWorld().TryGet<ui::UiWorldAnchorComponent>(Test.Ui.GetWorld().FindEntityByName("prompt"))->MaxDistanceM =
        0.0f;
    Test.Update(FrontCamera());
    CHECK(Test.Placed("prompt").Shown);
    Test.Ui.GetWorld().TryGet<ui::UiWorldAnchorComponent>(Test.Ui.GetWorld().FindEntityByName("prompt"))->MaxDistanceM =
        10.0f;

    // Within reach again, the camera far off in a big world: only the offset from the camera counts.
    ui::UiWorldView FarCamera = FrontCamera();
    FarCamera.CameraPosition = core::WorldPosition64{100000.0, 0.0, 100000.0};
    Prompt.Position = core::WorldPosition64{100000.0, 0.0, 99995.0};
    Test.Update(FarCamera);
    CHECK(Test.Placed("prompt").Shown);
    CHECK(Test.Placed("prompt").PositionPixels.x == Catch::Approx(910.0f));

    Test.Update(ui::UiWorldView{});
    CHECK_FALSE(Test.Placed("prompt").Shown);
}

TEST_CASE("A world anchor binds only a position", "[ui][anchor][bind]") {
    AnchorWorld Test;
    constexpr const char* BoolAnchor = R"({
      "schema_version": 5,
      "screen": "prompt",
      "entities": [
        {"uuid": "6f6b0c64-0000-4000-8000-0000000000d1", "name": "prompt", "components": {
          "Node": {"position_type": "Absolute"},
          "UiWorldAnchor": {},
          "UiBind": {"bindings": [{"to": "UiWorldAnchor.position", "from": "Prompt.open"}]}}}
      ]
    })";
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/other.ui.json", Parse(BoolAnchor)));
}
