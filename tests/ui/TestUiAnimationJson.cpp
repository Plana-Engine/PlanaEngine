// UiAnimation keys in .ui.json: the fields a key reads and writes, the keys it refuses, and clips with keys left out.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>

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

core::Json ParseJson(const char* Text) {
    const core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

std::string RefusalOf(const char* KeyJson) {
    const core::Result<ui::UiAnimationKey> Read = core::FieldCodec<ui::UiAnimationKey>::FromJson(ParseJson(KeyJson));
    REQUIRE_FALSE(Read.has_value());
    return Read.error().Message;
}

}  // namespace

TEST_CASE("A UiAnimation key reads its fields and writes back only the colors it names", "[ui][clip]") {
    const core::Result<ui::UiAnimationKey> Read = core::FieldCodec<ui::UiAnimationKey>::FromJson(ParseJson(
        R"({"TimeSec": 2, "TranslationPixels": [10, 20], "Scale": [2, 3], "Rotation": 45, "Opacity": 0.5,
            "FillColor": [1, 0, 0, 1], "Easing": "EaseInOut"})"
    ));
    REQUIRE(Read.has_value());
    const ui::UiAnimationKey& Key = *Read;
    CHECK(Key.TimeSec == 2.0f);
    CHECK(Key.TranslationPixels == core::Vec2{10.0f, 20.0f});
    CHECK(Key.Scale == core::Vec2{2.0f, 3.0f});
    CHECK(Key.Rotation.Value == 45.0f);
    CHECK(Key.Opacity == 0.5f);
    CHECK(Key.FillColor == std::optional{core::Vec4{1.0f, 0.0f, 0.0f, 1.0f}});
    CHECK_FALSE(Key.BorderColor.has_value());
    CHECK(Key.Easing == ui::UiEasing::EaseInOut);

    const core::Json Written = core::FieldCodec<ui::UiAnimationKey>::ToJson(Key);
    CHECK(Written["Easing"] == "EaseInOut");
    CHECK(Written.Contains("FillColor"));
    CHECK_FALSE(Written.Contains("BorderColor"));
    CHECK_FALSE(Written.Contains("TextColor"));
    const core::Result<ui::UiAnimationKey> ReadBack = core::FieldCodec<ui::UiAnimationKey>::FromJson(Written);
    REQUIRE(ReadBack.has_value());
    CHECK(test::ValueOf(ReadBack).FillColor == Key.FillColor);
    CHECK(test::ValueOf(ReadBack).Rotation.Value == 45.0f);
}

TEST_CASE("A null color in a UiAnimation key is no color", "[ui][clip]") {
    const core::Result<ui::UiAnimationKey> Read =
        core::FieldCodec<ui::UiAnimationKey>::FromJson(ParseJson(R"({"TimeSec": 0, "FillColor": null})"));
    CHECK_FALSE(test::ValueOf(Read).FillColor.has_value());
}

TEST_CASE("A UiAnimation key that is not one, names an unknown field or holds a bad value is refused", "[ui][clip]") {
    CHECK(RefusalOf("[1, 2]").contains("expected a key"));
    CHECK(RefusalOf(R"({"TimeSec": 0, "Color": [1, 0, 0, 1]})").contains("unknown key 'Color'"));
    CHECK(RefusalOf(R"({"TimeSec": 0, "Easing": "Bouncy"})").contains("Easing"));
    CHECK(RefusalOf(R"({"TimeSec": 0, "FillColor": "red"})").contains("FillColor"));
    CHECK(RefusalOf(R"({"TimeSec": 0, "Opacity": 2})").contains("opacity is from 0 to 1"));
    CHECK(RefusalOf(R"({"TimeSec": -1})").contains("TimeSec is at least 0"));
}

TEST_CASE("A UiAnimation with no keys changes nothing, and a color only a later key names starts there", "[ui][clip]") {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    world::World& Entities = Ui.GetWorld();
    ui::NodeComponent Node{};
    Node.Width = ui::UiLength::Px(100.0f);
    Node.Height = ui::UiLength::Px(100.0f);
    const world::EntityId Empty = Entities.Spawn();
    Entities.AddOrReplace<ui::NodeComponent>(Empty, Node);
    REQUIRE(
        Entities.ApplyEntityComponentsJson(Empty, ParseJson(R"({"UiAnimation": {"Keys": []}})"), core::FieldFilter::All)
    );
    const world::EntityId LateColor = Entities.Spawn();
    Entities.AddOrReplace<ui::NodeComponent>(LateColor, Node);
    REQUIRE(Entities.ApplyEntityComponentsJson(
        LateColor,
        ParseJson(R"({"UiAnimation": {"Keys": [{"TimeSec": 0, "Scale": [1, 1]},
                                          {"TimeSec": 1, "FillColor": [0, 0, 1, 1], "Easing": "Linear"}]}})"),
        core::FieldFilter::All
    ));

    const ui::UiFrameOptions Frame{.DeltaSec = 0.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080};
    REQUIRE(Ui.Update(Frame));
    const auto* Still = Entities.TryGet<ui::UiAnimationRuntimeComponent>(Empty);
    REQUIRE(Still != nullptr);
    CHECK(Still->Scale == core::Vec2{1.0f, 1.0f});
    CHECK(Still->Opacity == 1.0f);
    CHECK_FALSE(Still->FillColor.has_value());
    const auto* Late = Entities.TryGet<ui::UiAnimationRuntimeComponent>(LateColor);
    REQUIRE(Late != nullptr);
    CHECK(Late->FillColor == std::optional{core::Vec4{0.0f, 0.0f, 1.0f, 1.0f}});
}
