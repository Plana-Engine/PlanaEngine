#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "JsonRpcErrorCodes.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

std::string ErrorMessage(const core::Json& Response) {
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("error"));
    const std::string* Message = Response["error"]["message"].AsString();
    return Message != nullptr ? *Message : std::string();
}

std::string ErrorMessageOf(const core::Json& Item) {
    const std::string* Message = Item["error"].AsString();
    return Message != nullptr ? *Message : std::string();
}

bool StartsWith(std::string_view Text, std::string_view Prefix) {
    return Text.starts_with(Prefix);
}

}  // namespace

TEST_CASE("Agent tools name what is wrong with a request the schema accepts", "[agent][errors]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(plana::test::MakeHeadlessConfig("plana-agent-tool-errors")));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    i32 NextId = 1;
    const auto Call = [&](std::string_view Method, const core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", NextId++},
            {"method", std::string(Method)},
            {"params", Params},
        });
    };

    SECTION("sim_step refuses bad inputs before any frame runs") {
        const u64 FramesBefore = Engine.GetStats().FramesExecuted;
        const std::string NotUuid =
            ErrorMessage(Call("sim_step", {{"frames", 1}, {"observe", {{"entities", core::Json::MakeArray({5})}}}}));
        CHECK(NotUuid == "SimStepParams.observe: SimObserveParams.entities: element 0: expected string");
        CHECK(
            ErrorMessage(Call("sim_step", {{"inputs", core::Json::MakeArray({{{"keys", {"NotAKey"}}}})}})) ==
            "unknown KeyCode name 'NotAKey' in 'inputs.keys' (e.g. KeyW, Space, MouseLeft, GamepadSouth)"
        );
        CHECK(
            ErrorMessage(Call("sim_step", {{"inputs", core::Json::MakeArray({{{"keys", {"W"}}}})}})) ==
            "unknown KeyCode name 'W' in 'inputs.keys'; did you mean 'KeyW'?"
        );
        CHECK(StartsWith(
            ErrorMessage(Call("sim_step", {{"inputs", core::Json::MakeArray({{{"axes", {{"no_such_axis", 1.0f}}}}})}})),
            "inputs.axes: "
        ));
        core::Json TooMany = core::Json::MakeArray();
        for (i32 Entry = 0; Entry < 11; ++Entry) {
            TooMany.PushBack({{"repeat", 10000}});
        }
        CHECK(
            ErrorMessage(Call("sim_step", {{"inputs", TooMany}})) ==
            "total expanded 'inputs' count exceeds safety cap (100000)"
        );
        for (const char* Axis : {"move_axis", "look_delta"}) {
            CHECK(
                ErrorMessage(Call("sim_step", {{"inputs", core::Json::MakeArray({{{Axis, {0.0, 1.0e300}}}})}})) ==
                std::string("SimStepParams.inputs: element 0: SimInputFrameParams.") + Axis +
                    ": expected finite [x, y] numeric array"
            );
        }
        CHECK(Engine.GetStats().FramesExecuted == FramesBefore);
    }

    SECTION("The tool schema names the array item it refuses") {
        const std::string Message = ErrorMessage(
            Call("sim_step", {{"inputs", core::Json::MakeArray({core::Json::MakeObject(), {{"no_such_key", 1}}})}})
        );
        CHECK(Message.find("inputs: element 1") != std::string::npos);
        CHECK(Message.find("no_such_key") != std::string::npos);
        CHECK(Message.find("element 0") == std::string::npos);
    }

    SECTION("sim_step observation reports each failed item after the frames ran") {
        const core::Json Response = Call(
            "sim_step",
            {{"frames", 1},
             {"observe",
              {{"entities", core::Json::MakeArray({"00000000-0000-4000-8000-00000000dead"})},
               {"engine_state", core::Json::MakeArray({"no_such_subsystem"})},
               {"query", {{"with_components", core::Json::MakeArray({1})}}},
               {"capture", true}}}}
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Observed = Response["result"]["observe"];
        CHECK(Observed["entities"][0].Contains("error"));
        CHECK(ErrorMessageOf(Observed["engine_state"]["no_such_subsystem"])
                  .starts_with("unknown subsystem 'no_such_subsystem' (known: all, agent, "));
        CHECK(ErrorMessageOf(Observed["query"]).starts_with("world_query: "));
        CHECK(ErrorMessageOf(Observed["capture"]).find("GPU rendering is inactive") != std::string::npos);
    }

    SECTION("Entity tools refuse a bad uuid, a taken uuid and an unknown component") {
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"name", "Probe"}, {"uuid", "not-a-uuid"}})) ==
            "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)"
        );
        const std::string Uuid = "0b3e7f1c-2d4a-4c6e-8f10-123456789abc";
        REQUIRE(Call("entity_spawn", {{"name", "Probe"}, {"uuid", Uuid}}).Contains("result"));
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"name", "ProbeAgain"}, {"uuid", Uuid}})) ==
            "an entity with uuid " + Uuid + " already exists; use entity_patch to change it"
        );
        CHECK(
            ErrorMessage(Call("entity_patch", {{"uuid", Uuid}, {"remove_components", {"NoSuchComponent"}}})) ==
            "unknown component type 'NoSuchComponent'"
        );
    }

    SECTION("world_query refuses an unknown component name in every list") {
        for (const char* List : {"with_components", "without_components", "show_components"}) {
            CHECK(
                ErrorMessage(Call("world_query", {{List, core::Json::MakeArray({"NoSuchComponent"})}})) ==
                std::string(List) + ": unknown component type 'NoSuchComponent'"
            );
        }
    }

    SECTION("Entity tools refuse look_at together with a rotation") {
        const std::string Uuid = "7d2e3f4a-5b6c-4d7e-8f90-0123456789ab";
        const core::Json Turned{{"Transform", {{"rotation", {0.0, 90.0, 0.0}}}}};
        const core::Json LookAt = core::Json::MakeArray({0.0, 0.0, 5.0});
        const std::string Expected =
            "look_at and Transform.rotation both set the entity's rotation; give only one of them";
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"uuid", Uuid}, {"components", Turned}, {"look_at", LookAt}})) ==
            Expected
        );
        REQUIRE(Call("entity_spawn", {{"uuid", Uuid}, {"components", Turned}}).Contains("result"));
        CHECK(
            ErrorMessage(Call("entity_patch", {{"uuid", Uuid}, {"components", Turned}, {"look_at", LookAt}})) ==
            Expected
        );
    }

    SECTION("entity_patch refuses removing engine state before it changes anything") {
        const std::string Uuid = "5c1d2e3f-4a5b-4c6d-8e7f-0123456789ab";
        REQUIRE(Call("entity_spawn", {{"name", "Probe"}, {"uuid", Uuid}}).Contains("result"));
        const core::Json EditsBefore = Engine.GetSceneEdits().Inspect();
        CHECK(
            ErrorMessage(Call(
                "entity_patch",
                {{"uuid", Uuid}, {"set_name", "Renamed"}, {"remove_components", {"RigidBodyRuntime"}}}
            )) == "RigidBodyRuntime is engine state only its module adds or removes"
        );
        const core::Uuid ProbeUuid = test::ValueOf(core::Uuid::Parse(Uuid));
        const world::World& World = Engine.GetWorld();
        const auto* Name = World.TryGet<world::NameComponent>(World.FindEntityByUuid(ProbeUuid));
        REQUIRE(Name != nullptr);
        CHECK(Name->Name == "Probe");
        CHECK(Engine.GetSceneEdits().Inspect() == EditsBefore);
    }

    SECTION("Debug draw, subsystem inspect and play speed") {
        CHECK(
            ErrorMessage(Call("debug_draw", {{"line", {{"start", {0.0, 0.0, 0.0}}}}})) ==
            "DebugDrawParams.line: DebugDrawLineParams: missing required field 'end'"
        );
        CHECK(
            ErrorMessage(Call("debug_draw", {{"box", {{"color", {1.0, 1.0, 1.0, 1.0e300}}}}})) ==
            "DebugDrawParams.box: DebugDrawBoxParams.color: expected finite [x, y, z, w] numeric array"
        );
        CHECK(Call(
                  "debug_draw",
                  {{"line", {{"start", {0.0, 0.0, 0.0}}, {"end", {1.0, 2.0, 3.0}}, {"color", {1.0, 0.0, 0.0, 1.0}}}}}
        ).Contains("result"));
        CHECK(Call("debug_draw", {{"box", {{"center", {1.0, 0.0, 0.0}}, {"half_extents", {0.2, 0.2, 0.2}}}}})
                  .Contains("result"));
        CHECK(Call("debug_draw", {{"box", core::Json::MakeObject()}}).Contains("result"));
        CHECK(ErrorMessage(Call("debug_draw", {{"sphere", {{"length", 2.0}}}})).find("length") != std::string::npos);
        CHECK(Call("engine_state", {{"subsystem", "agent"}}).Contains("result"));
        const core::Json Speed = Call("sim_set_speed", {{"speed", 2.0}});
        REQUIRE(Speed.Contains("result"));
        CHECK(Speed["result"]["previous_speed"].AsF64() == 1.0);
    }

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("A tool that fails inside the engine answers a JSON-RPC internal error", "[agent][errors]") {
    STATIC_CHECK(agent::RpcCodeForToolFailure("prefab_spawn", core::ErrorCode::Internal) == -32603);
    STATIC_CHECK(agent::RpcCodeForToolFailure("prefab_spawn", core::ErrorCode::InvalidData) == -32602);
    STATIC_CHECK(agent::RpcCodeForToolFailure("prefab_spawn", core::ErrorCode::NotFound) == -32602);
    STATIC_CHECK(agent::RpcCodeForToolFailure("render_capture", core::ErrorCode::Internal) == -32000);
    STATIC_CHECK(agent::RpcCodeForToolFailure("engine_rebuild_restart", core::ErrorCode::InvalidData) == -32000);
}
