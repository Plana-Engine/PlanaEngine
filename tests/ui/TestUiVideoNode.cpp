// VideoNode: a drawn Node asks the video player for its picture every frame and draws it as a VideoRect over its box,
// and its FinishedAction must be a UI action the game handles.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/StringId.h"
#include "plana/core/UiDrawList.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

namespace {

constexpr const char* Popup = R"({
  "schema_version": 5,
  "screen": "tutorial",
  "entities": [
    {"uuid": "7b000000-0000-4000-8000-000000000001", "name": "clip", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "640px", "height": "360px"},
      "VideoNode": {"video": "game://videos/tutorial", "loop": true, "finished_action": "tutorial.done"}}}
  ]
})";

core::Json Parse(const char* Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

struct VideoNodeWorld {
    std::vector<ui::UiVideoShow> Shows;
    std::optional<ui::UiVideoFrame> Picture;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = test::MakeContentFileReader(),
        .PlayVideo = [this](const ui::UiVideoShow& Shown) {
            Shows.push_back(Shown);
            return Picture;
        },
    }};

    VideoNodeWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetActionNames({"tutorial.done"_id});
        REQUIRE(Ui.LoadScreen("game://ui/tutorial.ui.json", Parse(Popup)));
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }
};

}  // namespace

TEST_CASE("A VideoNode draws the player's picture over its box every frame it is drawn", "[ui][video]") {
    VideoNodeWorld Test;
    Test.Update();
    REQUIRE(Test.Shows.size() == 1u);
    CHECK(Test.Shows[0].Video == "game://videos/tutorial");
    CHECK(Test.Shows[0].Loop);
    CHECK(Test.Shows[0].FinishedAction == "tutorial.done"_id);
    CHECK(Test.Ui.GetDrawList().Commands.empty());

    Test.Picture = ui::UiVideoFrame{
        .LumaTextureIndex = 5u,
        .Chroma = core::UiVideoPlanes{.ChromaBlueTextureIndex = 6u, .ChromaRedTextureIndex = 7u},
    };
    Test.Update();
    REQUIRE(Test.Shows.size() == 2u);
    CHECK(Test.Shows[1].NodeKey == Test.Shows[0].NodeKey);
    const core::UiDrawList& Drawn = Test.Ui.GetDrawList();
    REQUIRE(Drawn.Commands.size() == 1u);
    const core::UiDrawCommand& Video = Drawn.Commands[0];
    CHECK(Video.Kind == core::UiShapeKind::VideoRect);
    CHECK(Video.BindlessTextureIndex == 5u);
    CHECK(Video.Video.ChromaBlueTextureIndex == 6u);
    CHECK(Video.Video.ChromaRedTextureIndex == 7u);
    CHECK(Video.Rect.Size.x > 0.0f);
}

TEST_CASE("A VideoNode's FinishedAction must be a UI action the game handles", "[ui][video]") {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    CHECK_FALSE(Ui.LoadScreen("game://ui/tutorial.ui.json", Parse(Popup)));
    Ui.SetActionNames({"tutorial.done"_id});
    CHECK(Ui.LoadScreen("game://ui/tutorial.ui.json", Parse(Popup)));
}
