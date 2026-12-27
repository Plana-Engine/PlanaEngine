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
    const std::string* Message = Item["Error"].AsString();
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
            ErrorMessage(Call("sim_step", {{"Frames", 1}, {"Observe", {{"Entities", core::Json::MakeArray({5})}}}}));
        CHECK(NotUuid == "SimStepParams.Observe: SimObserveParams.Entities: element 0: expected string");
        CHECK(
            ErrorMessage(Call("sim_step", {{"Inputs", core::Json::MakeArray({{{"Keys", {"NotAKey"}}}})}})) ==
            "unknown KeyCode name 'NotAKey' in 'inputs.keys' (e.g. KeyW, Space, MouseLeft, GamepadSouth)"
        );
        CHECK(
            ErrorMessage(Call("sim_step", {{"Inputs", core::Json::MakeArray({{{"Keys", {"W"}}}})}})) ==
            "unknown KeyCode name 'W' in 'inputs.keys'; did you mean 'KeyW'?"
        );
        CHECK(StartsWith(
            ErrorMessage(Call("sim_step", {{"Inputs", core::Json::MakeArray({{{"Axes", {{"NoSuchAxis", 1.0f}}}}})}})),
            "Inputs.Axes: "
        ));
        core::Json TooMany = core::Json::MakeArray();
        for (i32 Entry = 0; Entry < 11; ++Entry) {
            TooMany.PushBack({{"Repeat", 10000}});
        }
        CHECK(
            ErrorMessage(Call("sim_step", {{"Inputs", TooMany}})) ==
            "total expanded 'Inputs' count exceeds safety cap (100000)"
        );
        for (const char* Axis : {"MoveAxis", "LookDelta"}) {
            CHECK(
                ErrorMessage(Call("sim_step", {{"Inputs", core::Json::MakeArray({{{Axis, {0.0, 1.0e300}}}})}})) ==
                std::string("SimStepParams.Inputs: element 0: SimInputFrameParams.") + Axis +
                    ": expected finite [x, y] numeric array"
            );
        }
        CHECK(Engine.GetStats().FramesExecuted == FramesBefore);
    }

    SECTION("The tool schema names the array item it refuses") {
        const std::string Message = ErrorMessage(
            Call("sim_step", {{"Inputs", core::Json::MakeArray({core::Json::MakeObject(), {{"NoSuchKey", 1}}})}})
        );
        CHECK(Message.find("Inputs: element 1") != std::string::npos);
        CHECK(Message.find("NoSuchKey") != std::string::npos);
        CHECK(Message.find("element 0") == std::string::npos);
    }

    SECTION("sim_step observation reports each failed item after the frames ran") {
        const core::Json Response = Call(
            "sim_step",
            {{"Frames", 1},
             {"Observe",
              {{"Entities", core::Json::MakeArray({"00000000-0000-4000-8000-00000000dead"})},
               {"EngineState", core::Json::MakeArray({"no_such_subsystem"})},
               {"Query", {{"WithComponents", core::Json::MakeArray({1})}}},
               {"Capture", true}}}}
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Observed = Response["result"]["Observe"];
        CHECK(Observed["Entities"][0].Contains("Error"));
        CHECK(ErrorMessageOf(Observed["EngineState"]["no_such_subsystem"])
                  .starts_with("unknown subsystem 'no_such_subsystem' (known: all, agent, "));
        CHECK(ErrorMessageOf(Observed["Query"]).starts_with("world_query: "));
        CHECK(ErrorMessageOf(Observed["Capture"]).find("GPU rendering is inactive") != std::string::npos);
    }

    SECTION("Entity tools refuse a bad uuid, a taken uuid and an unknown component") {
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"Name", "Probe"}, {"Uuid", "not-a-uuid"}})) ==
            "invalid 'Uuid' format (expected non-zero 8-4-4-4-12 hex)"
        );
        const std::string Uuid = "0b3e7f1c-2d4a-4c6e-8f10-123456789abc";
        REQUIRE(Call("entity_spawn", {{"Name", "Probe"}, {"Uuid", Uuid}}).Contains("result"));
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"Name", "ProbeAgain"}, {"Uuid", Uuid}})) ==
            "an entity with uuid " + Uuid + " already exists; use entity_patch to change it"
        );
        CHECK(
            ErrorMessage(Call("entity_patch", {{"Uuid", Uuid}, {"RemoveComponents", {"NoSuchComponent"}}})) ==
            "unknown component type 'NoSuchComponent'"
        );
    }

    SECTION("world_query refuses an unknown component name in every list") {
        for (const char* List : {"WithComponents", "WithoutComponents", "ShowComponents"}) {
            CHECK(
                ErrorMessage(Call("world_query", {{List, core::Json::MakeArray({"NoSuchComponent"})}})) ==
                std::string(List) + ": unknown component type 'NoSuchComponent'"
            );
        }
    }

    SECTION("Entity tools refuse LookAt together with a rotation") {
        const std::string Uuid = "7d2e3f4a-5b6c-4d7e-8f90-0123456789ab";
        const core::Json Turned{{"Transform", {{"Rotation", {0.0, 90.0, 0.0}}}}};
        const core::Json LookAt = core::Json::MakeArray({0.0, 0.0, 5.0});
        const std::string Expected =
            "LookAt and Transform.Rotation both set the entity's rotation; give only one of them";
        CHECK(
            ErrorMessage(Call("entity_spawn", {{"Uuid", Uuid}, {"Components", Turned}, {"LookAt", LookAt}})) == Expected
        );
        REQUIRE(Call("entity_spawn", {{"Uuid", Uuid}, {"Components", Turned}}).Contains("result"));
        CHECK(
            ErrorMessage(Call("entity_patch", {{"Uuid", Uuid}, {"Components", Turned}, {"LookAt", LookAt}})) == Expected
        );
    }

    SECTION("entity_patch refuses removing engine state before it changes anything") {
        const std::string Uuid = "5c1d2e3f-4a5b-4c6d-8e7f-0123456789ab";
        REQUIRE(Call("entity_spawn", {{"Name", "Probe"}, {"Uuid", Uuid}}).Contains("result"));
        const core::Json EditsBefore = Engine.GetSceneEdits().Inspect();
        CHECK(
            ErrorMessage(Call(
                "entity_patch",
                {{"Uuid", Uuid}, {"SetName", "Renamed"}, {"RemoveComponents", {"RigidBodyRuntime"}}}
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
            ErrorMessage(Call("debug_draw", {{"Line", {{"Start", {0.0, 0.0, 0.0}}}}})) ==
            "DebugDrawParams.Line: DebugDrawLineParams: missing required field 'End'"
        );
        CHECK(
            ErrorMessage(Call("debug_draw", {{"Box", {{"Color", {1.0, 1.0, 1.0, 1.0e300}}}}})) ==
            "DebugDrawParams.Box: DebugDrawBoxParams.Color: expected finite [x, y, z, w] numeric array"
        );
        CHECK(Call(
                  "debug_draw",
                  {{"Line", {{"Start", {0.0, 0.0, 0.0}}, {"End", {1.0, 2.0, 3.0}}, {"Color", {1.0, 0.0, 0.0, 1.0}}}}}
        ).Contains("result"));
        CHECK(Call("debug_draw", {{"Box", {{"Center", {1.0, 0.0, 0.0}}, {"HalfExtents", {0.2, 0.2, 0.2}}}}})
                  .Contains("result"));
        CHECK(Call("debug_draw", {{"Box", core::Json::MakeObject()}}).Contains("result"));
        CHECK(ErrorMessage(Call("debug_draw", {{"Sphere", {{"Length", 2.0}}}})).find("Length") != std::string::npos);
        CHECK(Call("engine_state", {{"Subsystem", "agent"}}).Contains("result"));
        const core::Json Speed = Call("sim_set_speed", {{"Speed", 2.0}});
        REQUIRE(Speed.Contains("result"));
        CHECK(Speed["result"]["PreviousSpeed"].AsF64() == 1.0);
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
