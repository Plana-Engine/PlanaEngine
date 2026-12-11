#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

using plana::operator""_id;

namespace {

[[nodiscard]] std::string PatchError(plana::platform::InputActionMap& Map, std::string_view Text) {
    const plana::u64 Revision = Map.GetRevision();
    const plana::core::Result<void> Patched =
        Map.PatchFromJson(plana::core::Json::Parse(Text).value_or(plana::core::Json()));
    if (Patched) {
        return "<accepted>";
    }
    CHECK(Map.GetRevision() == Revision);
    return Patched.error().Message;
}

}  // namespace

TEST_CASE("InputActionMap patches read move, actions and axes and reject malformed bindings", "[input]") {
    using namespace plana;
    using platform::KeyCode;

    platform::InputActionMap Map;
    REQUIRE(Map.PatchFromJson(plana::test::ParseJsonText(R"({
            "schema_version": 3,
            "default_context": "Walk",
            "contexts": {"Walk": {
                "camera_look": false,
                "move": {"forward": ["KeyW"], "backward": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]},
                "actions": {"jump": ["Space", "GamepadSouth"]},
                "axes": {"zoom": {"positive_keys": ["Equals"], "negative_keys": ["Minus"],
                                  "use_signed_axis_curve": true, "min_value": -2.0, "max_value": 2.0}}
            }}
        })")));
    CHECK(Map.GetActiveContext() == "Walk"_id);
    const platform::InputContextBindings* Walk = Map.FindContext("Walk"_id);
    REQUIRE(Walk != nullptr);
    CHECK_FALSE(Walk->CameraLook);
    REQUIRE(Walk->Move.has_value());
    const platform::InputMoveBinding Move = Walk->Move.value_or(platform::InputMoveBinding{});
    CHECK(Move.Forward == std::vector<KeyCode>{KeyCode::KeyW});
    CHECK(Move.Right == std::vector<KeyCode>{KeyCode::KeyD});
    CHECK(Walk->Actions.at("jump"_id) == std::vector<KeyCode>{KeyCode::Space, KeyCode::GamepadSouth});
    const platform::InputAxisBinding& Zoom = Walk->Axes.at("zoom"_id);
    CHECK(Zoom.PositiveKeys == std::vector<KeyCode>{KeyCode::Equals});
    CHECK(Zoom.NegativeKeys == std::vector<KeyCode>{KeyCode::Minus});
    CHECK(Zoom.UseSignedAxisCurve);
    CHECK(Zoom.MinValue == -2.0f);
    CHECK(Zoom.MaxValue == 2.0f);

    SECTION("a patch keeps what it does not name and null removes the move binding") {
        REQUIRE(Map.PatchFromJson(
            plana::test::ParseJsonText(R"({"default_context": null, "contexts": {"Walk": {"move": null,
                "actions": {"crouch": ["KeyC"]}}}})")
        ));
        const platform::InputContextBindings* Patched = Map.FindContext("Walk"_id);
        REQUIRE(Patched != nullptr);
        CHECK(Map.GetActiveContext() == "Walk"_id);
        CHECK_FALSE(Patched->Move.has_value());
        CHECK(Patched->Actions.at("jump"_id).size() == 2u);
        CHECK(Patched->Actions.at("crouch"_id) == std::vector<KeyCode>{KeyCode::KeyC});
        CHECK(Patched->Axes.contains("zoom"_id));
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
        const platform::InputContextBindings* Unchanged = Map.FindContext("Walk"_id);
        REQUIRE(Unchanged != nullptr);
        CHECK(Unchanged->Actions.at("jump"_id).size() == 2u);
        CHECK_FALSE(Map.HasContext("Run"_id));
    }
}

TEST_CASE("InputActionMap binding files save, load and refuse what they cannot read", "[input]") {
    using namespace plana;
    const test::ScopedTemporaryDirectory Folder("input_binding_files");
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));

    platform::InputActionMap Map;
    REQUIRE(Map.PatchFromJson(test::ParseJsonText(R"({"contexts": {"Walk": {"actions": {"jump": ["Space"]}}}})")));
    REQUIRE(Map.SaveToFile(Vfs, "engine://config/bindings.json"));
    platform::InputActionMap Loaded;
    REQUIRE(Loaded.LoadFromFile(Vfs, "engine://config/bindings.json"));
    CHECK(Loaded.HasContext("Walk"_id));
    const core::Result<void> Unmounted = Map.SaveToFile(Vfs, "bindings.json");
    REQUIRE_FALSE(Unmounted);
    CHECK(Unmounted.error().Code == core::ErrorCode::Refused);

    const core::Result<void> Missing = Loaded.LoadFromFile(Vfs, "engine://config/missing.json");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == core::ErrorCode::NotFound);
    REQUIRE(Vfs.WriteTextAtomic("engine://config/broken.json", "{ not json"));
    const core::Result<void> Broken = Loaded.LoadFromFile(Vfs, "engine://config/broken.json");
    REQUIRE_FALSE(Broken);
    CHECK(Broken.error().Code == core::ErrorCode::InvalidData);
    const core::Result<void> NotObject = Loaded.FromJson(core::Json::MakeArray());
    REQUIRE_FALSE(NotObject);
    CHECK(NotObject.error().Code == core::ErrorCode::InvalidData);
}

TEST_CASE("InputActionMap synthetic axis input refuses values it cannot produce", "[input][agent]") {
    using namespace plana;
    platform::InputActionMap Map;
    REQUIRE(Map.PatchFromJson(test::ParseJsonText(R"({"contexts": {"Walk": {"axes": {
        "zoom": {"positive_keys": ["Equals"], "min_value": -1.0, "max_value": 1.0},
        "turn": {"positive_keys": ["KeyD"], "negative_keys": ["KeyA"]}}}}})")));

    platform::InputFrame Frame{};
    const core::Result<core::StringId> NotFinite =
        Map.ApplyAxisToFrame("zoom"_id, std::numeric_limits<f32>::quiet_NaN(), Frame);
    REQUIRE_FALSE(NotFinite);
    CHECK(NotFinite.error().Code == core::ErrorCode::InvalidData);

    // zoom has no key for negative values.
    const core::Result<core::StringId> NoKey = Map.ApplyAxisToFrame("zoom"_id, -0.5f, Frame);
    REQUIRE_FALSE(NoKey);
    CHECK(NoKey.error().Code == core::ErrorCode::Unsupported);
    CHECK(NoKey.error().Message.find("no binding") != std::string::npos);

    // Zero presses nothing; a negative value presses the negative key.
    const core::Result<core::StringId> Zero = Map.ApplyAxisToFrame("turn"_id, 0.0f, Frame);
    REQUIRE(Zero);
    CHECK(*Zero == "Walk"_id);
    REQUIRE(Map.ApplyAxisToFrame("turn"_id, -1.0f, Frame));
    CHECK(Frame.IsKeyDown(platform::KeyCode::KeyA));
}
