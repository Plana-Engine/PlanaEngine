#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Angle.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// entity_local_to_world turns points in an anchor entity's space into world values, known answers first.

namespace {

using namespace plana;

core::Json QuatJson(const core::Quat& Rotation) {
    return core::Json{Rotation.w, Rotation.x, Rotation.y, Rotation.z};
}

core::DVec3 PositionOf(const core::Json& Point) {
    const core::Json& Position = Point["position"];
    return core::DVec3{
        Position[usize{0}].AsF64().value_or(1.0e9),
        Position[usize{1}].AsF64().value_or(1.0e9),
        Position[usize{2}].AsF64().value_or(1.0e9),
    };
}

core::Quat RotationOf(const core::Json& Point) {
    const core::Json& Rotation = Point["rotation"];
    return core::Quat{
        Rotation[usize{0}].AsF32().value_or(0.0f),
        Rotation[usize{1}].AsF32().value_or(0.0f),
        Rotation[usize{2}].AsF32().value_or(0.0f),
        Rotation[usize{3}].AsF32().value_or(0.0f),
    };
}

void CheckNear(const core::DVec3& Actual, const core::DVec3& Expected) {
    INFO("actual " << Actual.x << ", " << Actual.y << ", " << Actual.z);
    CHECK(Actual.x == Catch::Approx(Expected.x).margin(1.0e-5));
    CHECK(Actual.y == Catch::Approx(Expected.y).margin(1.0e-5));
    CHECK(Actual.z == Catch::Approx(Expected.z).margin(1.0e-5));
}

}  // namespace

TEST_CASE("entity_local_to_world places points in an anchor's space", "[agent]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-local-to-world")));
    Engine.ClearWorldScene("local_to_world");
    agent::AgentDispatcher Dispatcher(Engine);
    const auto Invoke = [&Dispatcher](std::string_view Method, const core::Json& Params, core::Json& OutResult) {
        i32 ErrorCode = 0;
        std::string Error;
        const bool Ok = test::InvokeTool(Dispatcher, Method, Params, OutResult, ErrorCode, Error);
        if (!Ok) {
            OutResult = core::Json{{"error", Error}};
        }
        return Ok;
    };
    const auto Spawn = [&Invoke](const core::Json& Transform) {
        core::Json Result;
        REQUIRE(Invoke("entity_spawn", {{"components", {{"Transform", Transform}}}}, Result));
        return *Result["uuid"].AsString();
    };

    // The anchor: at (1, 0, 2), turned +90 deg about +Y, so its front is -X and its right is -Z.
    const core::Quat YawLeft = glm::angleAxis(core::ToRadians(core::Degrees{90.0f}).Value, core::Axis::Up);
    const std::string Anchor = Spawn({{"position", {1.0, 0.0, 2.0}}, {"rotation", QuatJson(YawLeft)}});
    core::Json Result;

    SECTION("in front, to the right and up, with the anchor's rotation") {
        REQUIRE(Invoke(
            "entity_local_to_world",
            {{"uuid", Anchor},
             {"points",
              {{{"position", {0.0, 0.0, -2.0}}},
               {{"position", {1.0, 0.5, 0.0}}},
               {{"position", {0.0, 0.0, 0.0}}, {"rotation", QuatJson(YawLeft)}}}}},
            Result
        ));
        CHECK(Result["anchor"]["uuid"] == Anchor);
        REQUIRE(Result["points"].Size() == 3u);
        CheckNear(PositionOf(Result["points"][usize{0}]), core::DVec3{-1.0, 0.0, 2.0});
        CHECK(glm::dot(RotationOf(Result["points"][usize{0}]), YawLeft) == Catch::Approx(1.0f).margin(1.0e-5f));
        CheckNear(PositionOf(Result["points"][usize{1}]), core::DVec3{1.0, 0.5, 1.0});
        // A local quarter turn more: its front is world +Z.
        const core::Vec3 Front = RotationOf(Result["points"][usize{2}]) * core::Axis::Forward;
        CheckNear(core::DVec3{Front}, core::DVec3{0.0, 0.0, 1.0});
    }

    SECTION("a pitched anchor's front tilts with it; its scale never stretches the offset") {
        const core::Quat PitchDown = glm::angleAxis(core::ToRadians(core::Degrees{-30.0f}).Value, core::Axis::Right);
        const std::string Camera =
            Spawn({{"position", {0.0, 3.0, 0.0}}, {"rotation", QuatJson(PitchDown)}, {"scale", {2.0, 2.0, 2.0}}});
        REQUIRE(
            Invoke("entity_local_to_world", {{"uuid", Camera}, {"points", {{{"position", {0.0, 0.0, -2.0}}}}}}, Result)
        );
        const core::DVec3 Placed = PositionOf(Result["points"][usize{0}]);
        CheckNear(Placed, core::DVec3{0.0, 3.0 - 1.0, -2.0 * 0.8660254});
        CHECK(glm::length(Placed - core::DVec3{0.0, 3.0, 0.0}) == Catch::Approx(2.0).margin(1.0e-5));
    }

    SECTION("the result goes into entity_spawn as it is") {
        REQUIRE(
            Invoke("entity_local_to_world", {{"uuid", Anchor}, {"points", {{{"position", {0.0, 0.0, -2.0}}}}}}, Result)
        );
        const core::Json& Point = Result["points"][usize{0}];
        const std::string Placed = Spawn({{"position", Point["position"]}, {"rotation", Point["rotation"]}});
        Engine.GetWorld().SyncTransforms();
        const world::World& World = Engine.GetWorld();
        core::Uuid PlacedUuid{};
        REQUIRE(core::Uuid::TryParse(Placed, PlacedUuid));
        const auto* Global = World.TryGet<world::GlobalTransformComponent>(World.FindEntityByUuid(PlacedUuid));
        REQUIRE(Global != nullptr);
        CheckNear(Global->Position.OffsetFrom(core::WorldPosition64{}), core::DVec3{-1.0, 0.0, 2.0});
        CHECK(glm::dot(Global->Rotation, YawLeft) == Catch::Approx(1.0f).margin(1.0e-5f));
    }

    SECTION("refused: no such anchor, no Transform, a name, no points, a bad point, a zero rotation") {
        const auto Refused = [&Invoke, &Result](const core::Json& Params) {
            INFO(core::ToCompactJsonText(Params));
            CHECK_FALSE(Invoke("entity_local_to_world", Params, Result));
            return Result.StringOr("error");
        };
        const core::Json Front = {{{"position", {0.0, 0.0, -1.0}}}};
        CHECK(
            Refused({{"uuid", "018f3a10-0000-4000-8000-0000000000e9"}, {"points", Front}}).find("no alive entity") !=
            std::string::npos
        );
        core::Json Bare;
        REQUIRE(Invoke("entity_spawn", {{"name", "Bare"}}, Bare));
        CHECK(Refused({{"uuid", Bare["uuid"]}, {"points", Front}}).find("no Transform") != std::string::npos);
        CHECK_FALSE(Refused({{"name", "Bare"}, {"points", Front}}).empty());
        CHECK_FALSE(Refused({{"uuid", Anchor}, {"points", core::Json::MakeArray()}}).empty());
        CHECK_FALSE(Refused({{"uuid", Anchor}, {"points", {{{"position", {0.0, 1.0}}}}}}).empty());
        CHECK(
            Refused(
                {{"uuid", Anchor}, {"points", {{{"position", {0.0, 0.0, 0.0}}, {"rotation", {0.0, 0.0, 0.0, 0.0}}}}}}
            ).find("must not be zero") != std::string::npos
        );
    }

    Engine.Shutdown();
}
