#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "TestJsonText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

using plana::operator""_id;

namespace {

// Patches Bindings as tuning_patch does; the error message, or "<accepted>". A refused patch changes nothing.
[[nodiscard]] std::string PatchError(plana::platform::InputBindingsParams& Bindings, std::string_view Text) {
    const plana::core::TypeDescriptor& Descriptor = plana::platform::InputBindingsParams::DescribeType();
    const plana::core::Json Before = Descriptor.ToJson(&Bindings);
    const plana::core::Result<void> Patched =
        Descriptor.PatchFromJson(&Bindings, plana::core::Json::Parse(Text).value_or(plana::core::Json()));
    if (Patched) {
        return "<accepted>";
    }
    CHECK(Descriptor.ToJson(&Bindings) == Before);
    return Patched.error().Message;
}

}  // namespace

TEST_CASE("Input bindings read move, actions and axes and reject malformed bindings", "[input]") {
    using namespace plana;
    using platform::KeyCode;

    platform::InputBindingsParams Bindings{};
    REQUIRE(PatchError(Bindings, R"({
            "active_context": "Walk",
            "contexts": {"Walk": {
                "camera_look": false,
                "move": {"forward": ["KeyW"], "backward": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]},
                "actions": {"jump": ["Space", "GamepadSouth"]},
                "axes": {"zoom": {"positive_keys": ["Equals"], "negative_keys": ["Minus"],
                                  "use_signed_axis_curve": true, "min_value": -2.0, "max_value": 2.0}}
            }}
        })") == "<accepted>");
    CHECK(Bindings.ActiveContext == "Walk"_id);
    // A "contexts" value is every context: the engine's own are gone unless the value lists them.
    CHECK(Bindings.ListContextNames() == std::vector<core::StringId>{"Walk"_id});
    const platform::InputContextBindings* Walk = Bindings.FindContext("Walk"_id);
    REQUIRE(Walk != nullptr);
    CHECK_FALSE(Walk->CameraLook);
    REQUIRE(Walk->Move.has_value());
    const platform::InputMoveBinding Move = Walk->Move.value_or(platform::InputMoveBinding{});
    CHECK(Move.Forward.Keys == std::vector<KeyCode>{KeyCode::KeyW});
    CHECK(Move.Right.Keys == std::vector<KeyCode>{KeyCode::KeyD});
    CHECK(Walk->Actions.at("jump"_id).Keys == std::vector<KeyCode>{KeyCode::Space, KeyCode::GamepadSouth});
    const platform::InputAxisBinding& Zoom = Walk->Axes.at("zoom"_id);
    CHECK(Zoom.PositiveKeys.Keys == std::vector<KeyCode>{KeyCode::Equals});
    CHECK(Zoom.NegativeKeys.Keys == std::vector<KeyCode>{KeyCode::Minus});
    CHECK(Zoom.UseSignedAxisCurve);
    CHECK(Zoom.MinValue == -2.0f);
    CHECK(Zoom.MaxValue == 2.0f);

    SECTION("a context without a move binding is written with move null and reads back") {
        REQUIRE(
            PatchError(Bindings, R"({"contexts": {"Walk": {"move": null, "actions": {"crouch": ["KeyC"]}}}})") ==
            "<accepted>"
        );
        const platform::InputContextBindings* Patched = Bindings.FindContext("Walk"_id);
        REQUIRE(Patched != nullptr);
        CHECK_FALSE(Patched->Move.has_value());
        CHECK(Patched->CameraLook);  // a field the context value leaves out takes its default
        CHECK_FALSE(Patched->Actions.contains("jump"_id));
        CHECK(Patched->Actions.at("crouch"_id).Keys == std::vector<KeyCode>{KeyCode::KeyC});
        const core::Json Saved = platform::InputBindingsParams::DescribeType().ToJson(&Bindings);
        CHECK(Saved["contexts"]["Walk"]["move"].IsNull());
        platform::InputBindingsParams Reloaded{};
        REQUIRE(PatchError(Reloaded, core::ToCompactJsonText(Saved)) == "<accepted>");
        CHECK(platform::InputBindingsParams::DescribeType().ToJson(&Reloaded) == Saved);
    }

    SECTION("malformed patches are rejected whole with the key in the error") {
        CHECK(PatchError(Bindings, "[1]").find("expected JSON object") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"bindings": {}})").find("bindings") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"active_context": 4})").find("active_context") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"gamepad": {"radial_deadzone": "big"}})").find("radial_deadzone") !=
            std::string::npos
        );
        CHECK(PatchError(Bindings, R"({"contexts": []})").find("contexts") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"contexts": {"": {}}})").find("a name cannot be empty") != std::string::npos);
        CHECK(PatchError(Bindings, R"({"contexts": {"Walk": 1}})").find("Walk") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"camera_look": 1}}})").find("camera_look") !=
            std::string::npos
        );
        CHECK(PatchError(Bindings, R"({"contexts": {"Walk": {"colour": 1}}})").find("colour") != std::string::npos);
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"move": {"up": ["KeyQ"]}}}})").find("up") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"actions": {"jump": "Space"}}}})").find("jump") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"actions": {"jump": ["Spacebar"]}}}})")
                .find("unknown KeyCode \"Spacebar\"") != std::string::npos
        );
        // Function keys belong to the engine and DevTools (F5 play, F12 screenshot...).
        // F1 and F12, the two ends of the range, are refused too.
        for (const char* Key : {"F1", "F5", "F12"}) {
            INFO(Key);
            const std::string Patch =
                std::string(R"({"contexts": {"Walk": {"actions": {"menu": [")") + Key + R"("]}}}})";
            CHECK(PatchError(Bindings, Patch).find("games do not bind function keys") != std::string::npos);
        }
        // The axis range keeps to either side of 0, so its ends cannot cross.
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"axes": {"zoom": {"min_value": 1.0}}}}})")
                .find("min_value") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"axes": {"zoom": {"max_value": -0.5}}}}})")
                .find("max_value") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"axes": {"zoom": {"use_left_trigger": 1}}}}})")
                .find("use_left_trigger") != std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"axes": {"zoom": {"speed": 1}}}}})").find("speed") !=
            std::string::npos
        );
        CHECK(
            PatchError(Bindings, R"({"contexts": {"Walk": {"actions": {"jump": []}}, "Run": {"move": 1}}})")
                .find("move") != std::string::npos
        );

        // Nothing from the rejected patches leaked in.
        const platform::InputContextBindings* Unchanged = Bindings.FindContext("Walk"_id);
        REQUIRE(Unchanged != nullptr);
        CHECK(Unchanged->Actions.at("jump"_id).Keys.size() == 2u);
        CHECK(Bindings.FindContext("Run"_id) == nullptr);
    }
}

TEST_CASE("Input bindings describe their nested values in the JSON schema", "[input][core]") {
    const plana::core::Json Schema = plana::platform::InputBindingsParams::DescribeType().BuildJsonSchema();
    const plana::core::Json& Contexts = Schema["properties"]["contexts"];
    CHECK(Contexts["type"] == "object");
    const plana::core::Json& Context = Contexts["additionalProperties"];
    CHECK(Context["title"] == "InputContextBindings");
    // A move binding may be null (a context without a move vector).
    const plana::core::Json& Move = Context["properties"]["move"];
    REQUIRE(Move.Contains("anyOf"));
    CHECK(Move["anyOf"][1]["type"] == "null");
    CHECK(Move["anyOf"][0]["title"] == "InputMoveBinding");
    // Key lists name the bindable keys only.
    const plana::core::Json& KeyNames = Context["properties"]["actions"]["additionalProperties"]["items"]["enum"];
    bool HasSpace = false;
    bool HasF5 = false;
    for (const plana::core::Json& Name : KeyNames.Elements()) {
        HasSpace = HasSpace || Name == "Space";
        HasF5 = HasF5 || Name == "F5";
    }
    CHECK(HasSpace);
    CHECK_FALSE(HasF5);
}

TEST_CASE("InputActionMap synthetic axis input refuses values it cannot produce", "[input][agent]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    REQUIRE(PatchError(Bindings, R"({"active_context": "Walk", "contexts": {"Walk": {"axes": {
        "zoom": {"positive_keys": ["Equals"], "min_value": -1.0, "max_value": 1.0},
        "turn": {"positive_keys": ["KeyD"], "negative_keys": ["KeyA"]}}}}})") == "<accepted>");

    platform::InputFrame Frame{};
    const core::Result<core::StringId> NotFinite =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "zoom"_id, std::numeric_limits<f32>::quiet_NaN(), Frame);
    REQUIRE_FALSE(NotFinite);
    CHECK(NotFinite.error().Code == core::ErrorCode::InvalidData);

    // zoom has no key for negative values.
    const core::Result<core::StringId> NoKey =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "zoom"_id, -0.5f, Frame);
    REQUIRE_FALSE(NoKey);
    CHECK(NoKey.error().Code == core::ErrorCode::Unsupported);
    CHECK(NoKey.error().Message.find("no binding") != std::string::npos);

    // Zero presses nothing; a negative value presses the negative key.
    const core::Result<core::StringId> Zero =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "turn"_id, 0.0f, Frame);
    REQUIRE(Zero);
    CHECK(*Zero == "Walk"_id);
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "turn"_id, -1.0f, Frame));
    CHECK(Frame.IsKeyDown(platform::KeyCode::KeyA));
}
