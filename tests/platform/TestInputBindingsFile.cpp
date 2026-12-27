#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "TestJsonText.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

using plana::operator""_id;

namespace {

[[nodiscard]] std::string PatchError(plana::platform::InputBindingsParams& Bindings, std::string_view Text) {
    const plana::core::TypeDescriptor& Descriptor = plana::platform::InputBindingsParams::DescribeType();
    const plana::core::Json Before = Descriptor.ToJson(&Bindings, plana::core::FieldFilter::Saved);
    const plana::core::Result<void> Patched = Descriptor.PatchFromJson(
        &Bindings,
        plana::test::ValueOf(plana::core::Json::Parse(Text)),
        plana::core::FieldFilter::All
    );
    if (Patched) {
        return "<accepted>";
    }
    CHECK(Descriptor.ToJson(&Bindings, plana::core::FieldFilter::Saved) == Before);
    return Patched.error().Message;
}

}  // namespace

TEST_CASE("Input bindings read move, actions and axes and reject malformed bindings", "[input]") {
    using namespace plana;
    using platform::KeyCode;

    platform::InputBindingsParams Bindings{};
    REQUIRE(PatchError(Bindings, R"({
            "Contexts": {"Walk": {
                "CameraLook": false,
                "Move": {"Forward": ["KeyW"], "Backward": ["KeyS"], "Left": ["KeyA"], "Right": ["KeyD"]},
                "Actions": {"jump": ["Space", "GamepadSouth"]},
                "Axes": {"zoom": {"PositiveKeys": ["Equals"], "NegativeKeys": ["Minus"],
                                  "UseAxisResponseExponent": true, "MinValue": -2.0, "MaxValue": 2.0}}
            }}
        })") == "<accepted>");
    // The patch adds Walk beside the engine's contexts instead of replacing them.
    CHECK(Bindings.ListContextNames().size() == 4u);
    CHECK(Bindings.FindContext(platform::DefaultInputContext) != nullptr);
    CHECK(Bindings.FindContext(platform::FreeFlyCameraInputContext) != nullptr);
    CHECK(Bindings.FindContext(platform::UiInputContext) != nullptr);
    const platform::InputContextBindings* Walk = Bindings.FindContext("Walk"_id);
    REQUIRE(Walk != nullptr);
    CHECK_FALSE(Walk->CameraLook);
    REQUIRE(Walk->Move.has_value());
    const platform::InputMoveBinding Move = Walk->Move.value_or(platform::InputMoveBinding{});
    CHECK(Move.Forward.Keys == std::vector<KeyCode>{KeyCode::KeyW});
    CHECK(Move.Right.Keys == std::vector<KeyCode>{KeyCode::KeyD});
    CHECK(Bindings.ListActionKeys("Walk"_id, "jump"_id) == std::vector<KeyCode>{KeyCode::Space, KeyCode::GamepadSouth});
    // An action only another context binds is looked up there; an unbound one has no keys.
    CHECK(
        Bindings.ListActionKeys("Walk"_id, platform::UiConfirmAction) ==
        std::vector<KeyCode>{KeyCode::Enter, KeyCode::Space, KeyCode::GamepadSouth}
    );
    CHECK(Bindings.ListActionKeys("Walk"_id, "not_bound"_id).empty());
    CHECK(Walk->Actions.at("jump"_id).Keys == std::vector<KeyCode>{KeyCode::Space, KeyCode::GamepadSouth});
    const platform::InputAxisBinding& Zoom = Walk->Axes.at("zoom"_id);
    CHECK(Zoom.PositiveKeys.Keys == std::vector<KeyCode>{KeyCode::Equals});
    CHECK(Zoom.NegativeKeys.Keys == std::vector<KeyCode>{KeyCode::Minus});
    CHECK(Zoom.UseAxisResponseExponent);
    CHECK(Zoom.MinValue == -2.0f);
    CHECK(Zoom.MaxValue == 2.0f);

    SECTION("a context without a move binding is written with move null and reads back") {
        REQUIRE(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Move": null, "Actions": {"crouch": ["KeyC"]}}}})") ==
            "<accepted>"
        );
        const platform::InputContextBindings* Patched = Bindings.FindContext("Walk"_id);
        REQUIRE(Patched != nullptr);
        CHECK_FALSE(Patched->Move.has_value());
        CHECK(Patched->CameraLook);  // a field the context value leaves out takes its default
        CHECK_FALSE(Patched->Actions.contains("jump"_id));
        CHECK(Patched->Actions.at("crouch"_id).Keys == std::vector<KeyCode>{KeyCode::KeyC});
        const core::Json Saved =
            platform::InputBindingsParams::DescribeType().ToJson(&Bindings, plana::core::FieldFilter::Saved);
        CHECK(Saved["Contexts"]["Walk"]["Move"].IsNull());
        platform::InputBindingsParams Reloaded{};
        REQUIRE(PatchError(Reloaded, core::ToCompactJsonText(Saved)) == "<accepted>");
        CHECK(
            platform::InputBindingsParams::DescribeType().ToJson(&Reloaded, plana::core::FieldFilter::Saved) == Saved
        );
    }

    SECTION("malformed patches are rejected whole with the key in the error") {
        CHECK(PatchError(Bindings, "[1]").find("expected JSON object") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"Bindings": {}})").find("Bindings") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"ActiveContext": 4})").find("ActiveContext") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"Gamepad": {"RadialDeadzone": "big"}})").find("RadialDeadzone") !=
            std::string::npos
        );
        CHECK(PatchError(Bindings, R"({"Contexts": []})").find("Contexts") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"Contexts": {"": {}}})").find("a name cannot be empty") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"Contexts": {"Walk": 1}})").find("Walk") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"CameraLook": 1}}})").find("CameraLook") != std::string::npos
        );
        CHECK(PatchError(Bindings, R"({"Contexts": {"Walk": {"Colour": 1}}})").find("Colour") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Move": {"Up": ["KeyQ"]}}}})").find("Up") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Actions": {"jump": "Space"}}}})").find("jump") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Actions": {"jump": ["Spacebar"]}}}})")
                .find("unknown KeyCode \"Spacebar\"") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {"zoom": {"MinValue": 1.0}}}}})").find("MinValue") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {"zoom": {"MaxValue": -0.5}}}}})")
                .find("MaxValue") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {"zoom": {"Sources": ["LeftTriger"]}}}}})")
                .find("Sources") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {"zoom": {"Speed": 1}}}}})").find("Speed") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"Contexts": {"Walk": {"Actions": {"jump": []}}, "Run": {"Move": 1}}})")
                .find("Move") != std::string::npos
        );

        const platform::InputContextBindings* Unchanged = Bindings.FindContext("Walk"_id);
        REQUIRE(Unchanged != nullptr);
        CHECK(Unchanged->Actions.at("jump"_id).Keys.size() == 2u);
        CHECK(Bindings.FindContext("Run"_id) == nullptr);
    }
}

TEST_CASE("Input bindings describe their nested values in the JSON schema", "[input][core]") {
    const plana::core::Json Schema = plana::platform::InputBindingsParams::DescribeType().BuildJsonSchema();
    const plana::core::Json& Contexts = Schema["properties"]["Contexts"];
    CHECK(Contexts["type"] == "object");
    const plana::core::Json& Context = Contexts["additionalProperties"];
    CHECK(Context["title"] == "InputContextBindings");
    const plana::core::Json& Move = Context["properties"]["Move"];
    REQUIRE(Move.Contains("anyOf"));
    CHECK(Move["anyOf"][1]["type"] == "null");
    CHECK(Move["anyOf"][0]["title"] == "InputMoveBinding");
    const plana::core::Json& KeyNames = Context["properties"]["Actions"]["additionalProperties"]["items"]["enum"];
    bool HasSpace = false;
    bool HasF5 = false;
    for (const plana::core::Json& Name : KeyNames.Elements()) {
        HasSpace = HasSpace || Name == "Space";
        HasF5 = HasF5 || Name == "F5";
    }
    CHECK(HasSpace);
    CHECK(HasF5);
}

TEST_CASE("A game binds function keys like any other key", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    REQUIRE(PatchError(Bindings, R"({"Contexts": {"Default": {"Actions": {"map": ["F1", "F12"]}}}})") == "<accepted>");
    platform::InputFrame Frame{};
    Frame.SetKeyDown(platform::KeyCode::F12, true);
    platform::InputActionMap ActionMap;
    CHECK(ActionMap.Evaluate(Bindings, 1, "Default"_id, Frame).IsActionDown("map"_id));
}

TEST_CASE("Engine input actions have names of their own that no game action shares", "[input]") {
    using namespace plana;
    const platform::InputBindingsParams Bindings{};
    for (const auto& [ContextName, Context] : Bindings.Contexts) {
        for (const auto& [ActionName, Keys] : Context.Actions) {
            INFO(ContextName.GetText() << "/" << ActionName.GetText() << " has " << Keys.Keys.size() << " keys");
            const std::string_view Prefix = ContextName == platform::UiInputContext ? "ui_" : "fly_";
            CHECK(ActionName.GetText().starts_with(Prefix));
        }
    }
}

TEST_CASE("InputActionMap synthetic axis input refuses values it cannot produce", "[input][agent]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    REQUIRE(PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {
        "zoom": {"PositiveKeys": ["Equals"], "MinValue": -1.0, "MaxValue": 1.0},
        "turn": {"PositiveKeys": ["KeyD"], "NegativeKeys": ["KeyA"]}}}}})") == "<accepted>");

    platform::InputFrame Frame{};
    const core::Result<core::StringId> NotFinite = platform::InputActionMap::ApplyAxisToFrame(
        Bindings,
        "Walk"_id,
        "zoom"_id,
        std::numeric_limits<f32>::quiet_NaN(),
        Frame
    );
    REQUIRE_FALSE(NotFinite);
    CHECK(NotFinite.error().Code == core::ErrorCode::InvalidData);

    const core::Result<core::StringId> NoKey =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "Walk"_id, "zoom"_id, -0.5f, Frame);
    REQUIRE_FALSE(NoKey);
    CHECK(NoKey.error().Code == core::ErrorCode::Unsupported);
    CHECK(NoKey.error().Message.find("no binding") != std::string::npos);

    const core::Result<core::StringId> Zero =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "Walk"_id, "turn"_id, 0.0f, Frame);
    REQUIRE(Zero);
    CHECK(*Zero == "Walk"_id);
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Walk"_id, "turn"_id, -1.0f, Frame));
    CHECK(Frame.IsKeyDown(platform::KeyCode::KeyA));
}

TEST_CASE("On an axis with keys and a stick the largest magnitude wins", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    REQUIRE(
        PatchError(Bindings, R"({"Contexts": {"Walk": {"Axes": {
        "turn": {"PositiveKeys": ["KeyD"], "Sources": ["MoveAxisX"], "MinValue": -1.0, "MaxValue": 1.0}}}}})") ==
        "<accepted>"
    );
    platform::InputActionMap Map;
    platform::InputFrame Frame{};
    Frame.InjectedMove.x = -0.2f;
    CHECK(Map.Evaluate(Bindings, 1u, "Walk"_id, Frame).Axes.at("turn"_id) == -0.2f);
    Frame.SetKeyDown(platform::KeyCode::KeyD, true);
    CHECK(Map.Evaluate(Bindings, 1u, "Walk"_id, Frame).Axes.at("turn"_id) == 1.0f);
}
