#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestJsonText.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

namespace {

[[nodiscard]] std::string PatchError(plana::platform::InputActionMap& Map, std::string_view Text) {
    std::string Error;
    const plana::u64 Revision = Map.GetRevision();
    if (Map.PatchFromJson(plana::core::Json::Parse(Text).value_or(plana::core::Json()), Error)) {
        return "<accepted>";
    }
    CHECK(Map.GetRevision() == Revision);
    return Error;
}

}  // namespace

TEST_CASE("InputActionMap patches read move, actions and axes and reject malformed bindings", "[input]") {
    using namespace plana;
    using platform::KeyCode;

    platform::InputActionMap Map;
    std::string Error;
    REQUIRE(Map.PatchFromJson(
        plana::test::ParseJsonText(R"({
            "schema_version": 3,
            "default_context": "Walk",
            "contexts": {"Walk": {
                "camera_look": false,
                "move": {"forward": ["KeyW"], "backward": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]},
                "actions": {"jump": ["Space", "GamepadSouth"]},
                "axes": {"zoom": {"positive_keys": ["Equals"], "negative_keys": ["Minus"],
                                  "use_signed_axis_curve": true, "min_value": -2.0, "max_value": 2.0}}
            }}
        })"),
        Error
    ));
    CHECK(Map.GetActiveContext() == "Walk");
    const platform::InputContextBindings* Walk = Map.FindContext("Walk");
    REQUIRE(Walk != nullptr);
    CHECK_FALSE(Walk->CameraLook);
    REQUIRE(Walk->Move.has_value());
    const platform::InputMoveBinding Move = Walk->Move.value_or(platform::InputMoveBinding{});
    CHECK(Move.Forward == std::vector<KeyCode>{KeyCode::KeyW});
    CHECK(Move.Right == std::vector<KeyCode>{KeyCode::KeyD});
    CHECK(Walk->Actions.at("jump") == std::vector<KeyCode>{KeyCode::Space, KeyCode::GamepadSouth});
    const platform::InputAxisBinding& Zoom = Walk->Axes.at("zoom");
    CHECK(Zoom.PositiveKeys == std::vector<KeyCode>{KeyCode::Equals});
    CHECK(Zoom.NegativeKeys == std::vector<KeyCode>{KeyCode::Minus});
    CHECK(Zoom.UseSignedAxisCurve);
    CHECK(Zoom.MinValue == -2.0f);
    CHECK(Zoom.MaxValue == 2.0f);

    SECTION("a patch keeps what it does not name and null removes the move binding") {
        REQUIRE(Map.PatchFromJson(
            plana::test::ParseJsonText(R"({"default_context": null, "contexts": {"Walk": {"move": null,
                "actions": {"crouch": ["KeyC"]}}}})"),
            Error
        ));
        const platform::InputContextBindings* Patched = Map.FindContext("Walk");
        REQUIRE(Patched != nullptr);
        CHECK(Map.GetActiveContext() == "Walk");
        CHECK_FALSE(Patched->Move.has_value());
        CHECK(Patched->Actions.at("jump").size() == 2u);
        CHECK(Patched->Actions.at("crouch") == std::vector<KeyCode>{KeyCode::KeyC});
        CHECK(Patched->Axes.contains("zoom"));
    }

    SECTION("malformed patches are rejected whole with the key in the error") {
        CHECK(PatchError(Map, "[1]").find("must be an object") != std::string::npos);
        CHECK(PatchError(Map, R"({"schema_version": 2})").find("schema_version") != std::string::npos);
        CHECK(PatchError(Map, R"({"bindings": {}})").find("bindings") != std::string::npos);
        CHECK(PatchError(Map, R"({"default_context": ""})").find("default_context") != std::string::npos);
        CHECK(PatchError(Map, R"({"default_context": 4})").find("default_context") != std::string::npos);
        CHECK(PatchError(Map, R"({"gamepad": {"radial_deadzone": "big"}})").find("gamepad") != std::string::npos);
        CHECK(PatchError(Map, R"({"contexts": []})").find("contexts") != std::string::npos);
        CHECK(PatchError(Map, R"({"contexts": {"": {}}})").find("context name cannot be empty") != std::string::npos);
        CHECK(PatchError(Map, R"({"contexts": {"Walk": 1}})").find("Walk") != std::string::npos);
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"camera_look": 1}}})").find("camera_look") != std::string::npos
        );
        CHECK(PatchError(Map, R"({"contexts": {"Walk": {"colour": 1}}})").find("colour") != std::string::npos);
        CHECK(PatchError(Map, R"({"contexts": {"Walk": {"move": {"up": ["KeyQ"]}}}})").find("up") != std::string::npos);
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"actions": {"jump": "Space"}}}})").find("jump") !=
            std::string::npos
        );
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"actions": {"jump": ["Spacebar"]}}}})")
                .find("unknown KeyCode 'Spacebar'") != std::string::npos
        );
        // Function keys belong to the engine and DevTools (F5 play, F12 screenshot...).
        // F1 and F12, the two ends of the range, are refused too.
        for (const char* Key : {"F1", "F5", "F12"}) {
            INFO(Key);
            const std::string Patch =
                std::string(R"({"contexts": {"Walk": {"actions": {"menu": [")") + Key + R"("]}}}})";
            CHECK(PatchError(Map, Patch).find("games do not bind function keys") != std::string::npos);
        }
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"axes": {"zoom": {"min_value": 1.0, "max_value": 0.0}}}}})")
                .find("must be >= min_value") != std::string::npos
        );
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"axes": {"zoom": {"use_left_trigger": 1}}}}})")
                .find("use_left_trigger") != std::string::npos
        );
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"axes": {"zoom": {"speed": 1}}}}})").find("speed") !=
            std::string::npos
        );
        CHECK(
            PatchError(Map, R"({"contexts": {"Walk": {"actions": {"jump": []}}, "Run": {"move": 1}}})").find("move") !=
            std::string::npos
        );

        // Nothing from the rejected patches leaked in.
        const platform::InputContextBindings* Unchanged = Map.FindContext("Walk");
        REQUIRE(Unchanged != nullptr);
        CHECK(Unchanged->Actions.at("jump").size() == 2u);
        CHECK_FALSE(Map.HasContext("Run"));
    }
}
