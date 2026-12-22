// InputPrompt: a UI image showing the key of an input action for the device the player used last.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/InputPrompts.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PromptScreen = R"({
  "schema_version": 5,
  "screen": "prompt",
  "entities": [
    {"name": "prompt", "components": {
      "Node": {"width": "48px", "height": "48px"},
      "ImageNode": {},
      "InputPrompt": {"action": "interact"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

}  // namespace

TEST_CASE("An InputPrompt node shows the image of its action for the device in use", "[ui][input_prompt]") {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/prompt.ui.json", Parse(PromptScreen)));
    const auto Update = [&Ui] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    };
    const auto ShownImage = [&Ui]() -> std::string {
        const world::EntityId Prompt = Ui.GetWorld().FindEntityByName("prompt");
        const auto* Image = Ui.GetWorld().TryGet<ui::ImageNodeComponent>(Prompt);
        REQUIRE(Image != nullptr);
        return Image->Image;
    };

    Update();
    CHECK(ShownImage().empty());

    world::InputPrompts Prompts{};
    Prompts.ActionImages.emplace("interact"_id, "engine://ui/input_prompts/keyboard/e");
    Game.SetResource(Prompts);
    Update();
    CHECK(ShownImage() == "engine://ui/input_prompts/keyboard/e");

    Prompts.Device = platform::InputDeviceKind::Gamepad;
    Prompts.ActionImages["interact"_id] = "engine://ui/input_prompts/xbox/west";
    Game.SetResource(Prompts);
    Update();
    CHECK(ShownImage() == "engine://ui/input_prompts/xbox/west");

    Prompts.ActionImages.clear();
    Game.SetResource(Prompts);
    Update();
    CHECK(ShownImage().empty());
}
