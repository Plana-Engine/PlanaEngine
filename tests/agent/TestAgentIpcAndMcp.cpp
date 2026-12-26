#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestLogLevels.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentAuth.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcClient.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/cli/CliApp.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

plana::core::Json RequireCall(
    plana::agent::AgentIpcClient& Client,
    std::string_view Method,
    const plana::core::Json& Params
) {
    plana::core::Result<plana::core::Json> Response = Client.Call(Method, Params);
    INFO(Method << ": " << (Response ? std::string() : Response.error().Message));
    REQUIRE(Response);
    return *std::move(Response);
}

plana::core::Json CallMcpTool(
    plana::agent::McpServerBridge& Bridge,
    plana::i32 Id,
    const std::string& ToolName,
    const plana::core::Json& Args
) {
    const plana::core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"method", "tools/call"},
        {"params",
         {
             {"name", ToolName},
             {"arguments", Args},
         }},
    };
    const plana::core::Json Response = Bridge.HandleMessage(Request);
    REQUIRE(Response.Contains("result"));
    return Response["result"];
}

[[nodiscard]] plana::core::Json DriftBody(const plana::core::Json& LinearVelocityMps) {
    return {
        {"gravity_factor", 0.0},
        {"initial_linear_velocity_mps", LinearVelocityMps},
        {"linear_damping_per_sec", 0.0}
    };
}

[[nodiscard]] plana::core::Json DriftCollider() {
    return {{"shape", "Sphere"}, {"radius_m", 0.25}};
}
}  // namespace

TEST_CASE("Multi-instance AgentIpcServer isolation over ephemeral RuntimeConfig ports", "[agent][ipc][multiinstance]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime RuntimeA;
    plana::runtime::RuntimeConfig ConfigA{};
    ConfigA.InstanceName = "instance-alpha";
    ConfigA.Mode = plana::runtime::RuntimeMode::Headless;
    ConfigA.Graphics = plana::runtime::GraphicsMode::Disabled;
    ConfigA.AgentIpcPort = 0;

    plana::runtime::Runtime RuntimeB;
    plana::runtime::RuntimeConfig ConfigB = ConfigA;
    ConfigB.InstanceName = "instance-beta";

    REQUIRE(RuntimeA.Initialize(ConfigA));
    REQUIRE(RuntimeB.Initialize(ConfigB));

    plana::agent::EditorCommandRegistry CommandsA(RuntimeA);
    plana::agent::EditorCommandRegistry CommandsB(RuntimeB);
    plana::agent::AgentIpcServer ServerA(CommandsA, "test");
    plana::agent::AgentIpcServer ServerB(CommandsB, "test");
    const std::filesystem::path TokenDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_tokens_multi");
    REQUIRE(ServerA.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    REQUIRE(ServerB.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    REQUIRE(ServerA.GetAuthToken() != ServerB.GetAuthToken());

    const plana::u16 PortA = ServerA.GetBoundPort();
    const plana::u16 PortB = ServerB.GetBoundPort();
    REQUIRE(PortA != 0);
    REQUIRE(PortB != 0);
    REQUIRE(PortA != PortB);

    // Pump both runtimes in background owner threads (matching multi-instance server operation).
    std::thread OwnerPumpA([&]() {
        ServerA.ServeUntilShutdown();
    });
    std::thread OwnerPumpB([&]() {
        ServerB.ServeUntilShutdown();
    });

    plana::agent::AgentIpcClient ClientA;
    plana::agent::AgentIpcClient ClientB;
    ClientA.SetTokenDirectory(TokenDirectory.string());
    ClientB.SetTokenDirectory(TokenDirectory.string());
    REQUIRE(ClientA.Connect(PortA));
    REQUIRE(ClientB.Connect(PortB));

    plana::core::Json ResponseA;
    plana::core::Json ResponseB;

    ResponseA = RequireCall(ClientA, "entity_spawn", {{"name", "AlphaOnlyCar"}});
    REQUIRE(ResponseA["result"]["name"] == "AlphaOnlyCar");

    ResponseB = RequireCall(ClientB, "entity_spawn", {{"name", "BetaOnlyTruck"}});
    ResponseB = RequireCall(ClientB, "entity_spawn", {{"name", "BetaPedestrian"}});

    ResponseA = RequireCall(ClientA, "world_query", plana::core::Json::MakeObject());
    REQUIRE(ResponseA["result"]["total_alive"] == 1);
    REQUIRE(ResponseA["result"]["entities"][0]["name"] == "AlphaOnlyCar");

    ResponseB = RequireCall(ClientB, "world_query", plana::core::Json::MakeObject());
    REQUIRE(ResponseB["result"]["total_alive"] == 2);

    const plana::core::Json Initialized = RequireCall(ClientA, "initialize", {{"protocolVersion", "2025-06-18"}});
    CHECK(Initialized["result"]["protocolVersion"] == "2025-06-18");
    CHECK(Initialized["result"].StringOr("instructions").find("axis convention") != std::string::npos);
    const plana::core::Json Listed = RequireCall(ClientA, "tools/list", plana::core::Json::MakeObject());
    CHECK(Listed["result"]["tools"].Size() > 10u);
    const auto CallTool = [&ClientA](std::string_view Tool, const plana::core::Json& Arguments) {
        const plana::core::Json Answer = RequireCall(ClientA, "tools/call", {{"name", Tool}, {"arguments", Arguments}});
        REQUIRE(Answer.Contains("result"));
        return Answer["result"];
    };
    const plana::core::Json InspectCall = CallTool("engine_state", {{"subsystem", "all"}});
    REQUIRE(InspectCall["isError"] == false);
    REQUIRE(InspectCall["structuredContent"]["instance_name"] == "instance-alpha");

    const plana::core::Json Catalog =
        plana::test::ReadJsonFile(plana::agent::GetAgentToolCatalogFilePath(TokenDirectory));
    CHECK(Catalog["tools"].Size() == Listed["result"]["tools"].Size());
    CHECK(Catalog["instructions"] == Initialized["result"]["instructions"]);

    const plana::core::Json QuitCall = CallTool("engine_quit", plana::core::Json::MakeObject());
    REQUIRE(QuitCall["isError"] == false);
    REQUIRE(QuitCall["structuredContent"]["quitting"] == true);
    ResponseB = RequireCall(ClientB, "engine_quit", plana::core::Json::MakeObject());

    OwnerPumpA.join();
    OwnerPumpB.join();

    ClientA.Disconnect();
    ClientB.Disconnect();
    ServerA.Stop();
    ServerB.Stop();
    RuntimeA.Shutdown();
    RuntimeB.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(TokenDirectory, Ec);
}

TEST_CASE("AgentIpcServer and AgentIpcClient say why they cannot start or connect", "[agent][ipc]") {
    plana::agent::AgentIpcClient Client;
    CHECK(plana::test::FailureMessage(Client.Connect(0)) == "port 0 is not a valid agent port");
    CHECK(plana::test::FailureMessage(Client.Connect(4000, "not-an-ip")) == "'not-an-ip' is not an IPv4 address");

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "ipc-errors";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    plana::test::ScopedTemporaryDirectory Tokens("plana_agent_tokens_errors");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentIpcServer Server(Commands, "test");
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = (Tokens.Path / "server").string()}));
    const plana::u16 Port = Server.GetBoundPort();
    CHECK(Server.Start().has_value());

    plana::agent::AgentIpcServer SamePort(Commands, "test");
    CHECK(
        plana::test::FailureMessage(SamePort.Start({.Port = Port, .WriteTokenFile = false}))
            .ends_with("cannot be bound (another process may hold it)")
    );

    std::ofstream(Tokens.Path / "blocked") << "not a directory";
    plana::agent::AgentIpcServer Blocked(Commands, "test");
    CHECK(
        plana::test::FailureMessage(Blocked.Start({.Port = 0, .TokenDirectory = (Tokens.Path / "blocked").string()}))
            .ends_with("cannot be written")
    );

    Client.SetTokenDirectory((Tokens.Path / "empty").string());
    CHECK(
        plana::test::FailureMessage(Client.Connect(Port)).starts_with(std::format("no agent token for port {}", Port))
    );

    Server.Stop();
    CHECK(plana::test::FailureMessage(Client.Connect(Port)) == std::format("could not connect to 127.0.0.1:{}", Port));
    Engine.Shutdown();
}

TEST_CASE("MCP stdio stream framing (NDJSON & Content-Length) and tools/list schema", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    plana::agent::McpServerBridge Bridge(Dispatcher);

    std::ostringstream InputBuilder;
    InputBuilder << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05"}})"
                 << "\n";
    InputBuilder << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << "\n";
    InputBuilder << R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}})" << "\n";
    InputBuilder << R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"engine_quit","arguments":{}}})"
                 << "\n";

    std::istringstream Input(InputBuilder.str());
    std::ostringstream Output;
    REQUIRE(Bridge.RunStreamLoop(Input, Output) == 0);

    std::istringstream OutputLines(Output.str());
    std::string Line1;
    std::string Line2;
    std::string Line3;
    REQUIRE(std::getline(OutputLines, Line1));
    REQUIRE(std::getline(OutputLines, Line2));
    REQUIRE(std::getline(OutputLines, Line3));

    const auto InitializeResponse = plana::test::ParseJsonText(Line1);
    REQUIRE(InitializeResponse["id"] == 1);
    REQUIRE(InitializeResponse["result"]["serverInfo"]["name"] == "plana-engine");
    REQUIRE(InitializeResponse["result"]["instructions"].IsString());
    CHECK(InitializeResponse["result"]["instructions"].AsString()->find("local -Z axis") != std::string::npos);
    CHECK(InitializeResponse["result"]["instructions"].AsString()->find("Exposure.ev100") != std::string::npos);

    const auto ToolsResponse = plana::test::ParseJsonText(Line2);
    REQUIRE(ToolsResponse["id"] == 2);
    REQUIRE(ToolsResponse["result"]["tools"].Size() >= 10);
    bool ListsQuit = false;
    bool ListsReload = false;
    for (const auto& Tool : ToolsResponse["result"]["tools"].Elements()) {
        ListsQuit = ListsQuit || Tool["name"] == "engine_quit";
        ListsReload = ListsReload || Tool["name"] == "scene_reload";
    }
    CHECK(ListsQuit);
    CHECK(ListsReload);
    REQUIRE(Commands.IsQuitRequested());

    const plana::core::Json BadParamResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 99},
        {"method", "sim_step"},
        {"params", {{"frames", "not_a_number"}}},
    });
    REQUIRE(BadParamResponse.Contains("error"));

    const std::string PingBody = R"({"jsonrpc":"2.0","id":4,"method":"ping"})";
    std::ostringstream HdrInputBuilder;
    HdrInputBuilder << "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n"
                    << "Content-Length: " << PingBody.size() << "\r\n\r\n"
                    << PingBody;
    const std::string ShutdownBody =
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"engine_quit","arguments":{}}})";
    HdrInputBuilder << "Content-Length: " << ShutdownBody.size() << "\r\n\r\n" << ShutdownBody;

    std::istringstream HdrInput(HdrInputBuilder.str());
    std::ostringstream HdrOutput;
    plana::agent::EditorCommandRegistry Commands2(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher2(Commands2, "test");
    plana::agent::McpServerBridge Bridge2(Dispatcher2);
    REQUIRE(Bridge2.RunStreamLoop(HdrInput, HdrOutput) == 0);
    REQUIRE(HdrOutput.str().find("Content-Length:") != std::string::npos);

    EngineRuntime.Shutdown();
}

TEST_CASE("An MCP answer carries the warnings logged since the last answer", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    PLANA_LOG_WARN("logged before the AI connects");
    plana::agent::McpServerBridge Bridge(Dispatcher);
    const auto Ask = [&](const plana::core::Json& Arguments) {
        return plana::core::Json(CallMcpTool(Bridge, 1, "engine_state", Arguments)["structuredContent"]);
    };
    const plana::core::Json Good{{"subsystem", "jobs"}};

    CHECK_FALSE(Ask(Good).Contains("new_log_problems"));
    PLANA_LOG_INFO("nothing wrong");
    CHECK_FALSE(Ask(Good).Contains("new_log_problems"));
    PLANA_LOG_WARN("the paint is broken");
    const plana::core::Json Problems = Ask(Good)["new_log_problems"];
    REQUIRE(Problems["lines"].Size() == 1u);
    CHECK(Problems["lines"][0]["message"] == plana::core::Json("the paint is broken"));
    CHECK_FALSE(Ask(Good).Contains("new_log_problems"));

    PLANA_LOG_ERROR("the floor is broken");
    CHECK(Ask({{"subsystem", "no_such_part"}}).Contains("new_log_problems"));
}

TEST_CASE("An MCP call whose arguments are not an object is refused, not run without them", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(plana::test::MakeHeadlessConfig("plana-mcp-arguments")));
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    plana::agent::McpServerBridge Bridge(Dispatcher);
    const auto Send = [&Bridge](const plana::core::Json& Params) {
        return Bridge.HandleMessage({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", Params}});
    };
    constexpr plana::i32 InvalidParams = -32602;
    CHECK(Send({{"name", "engine_quit"}, {"arguments", "{}"}})["error"]["code"] == InvalidParams);
    CHECK(Send("engine_quit")["error"]["code"] == InvalidParams);
    CHECK_FALSE(Commands.IsQuitRequested());

    CHECK(Send({{"name", "engine_quit"}, {"arguments", nullptr}}).Contains("result"));
    CHECK(Commands.IsQuitRequested());
}

TEST_CASE("JSON-RPC Content-Length headers match any letter case and refuse trailing junk", "[agent][ipc][mcp]") {
    using plana::agent::ContentLengthHeader;
    using plana::agent::ParseContentLengthHeader;

    CHECK(plana::agent::IsJsonRpcFramingHeader("Content-Length: 10"));
    CHECK(plana::agent::IsJsonRpcFramingHeader("CONTENT-LENGTH: 10"));
    CHECK(plana::agent::IsJsonRpcFramingHeader("content-Type: application/json"));
    CHECK_FALSE(plana::agent::IsJsonRpcFramingHeader(R"({"jsonrpc":"2.0"})"));
    CHECK_FALSE(plana::agent::IsJsonRpcFramingHeader("Content-Len"));

    plana::usize Length = 0;
    CHECK(ParseContentLengthHeader("Content-Length: 10", Length) == ContentLengthHeader::Valid);
    CHECK(Length == 10u);
    CHECK(ParseContentLengthHeader("cOnTeNt-LeNgTh:\t42 ", Length) == ContentLengthHeader::Valid);
    CHECK(Length == 42u);
    CHECK(ParseContentLengthHeader("Content-Type: text/plain", Length) == ContentLengthHeader::NotContentLength);
    Length = 7;
    for (const std::string_view Bad :
         {"Content-Length: 10abc",
          "Content-Length: -1",
          "Content-Length:",
          "Content-Length: 1 0",
          "Content-Length: 99999999999999999999999",
          "Content-Length: 67108865"}) {
        INFO(Bad);
        CHECK(ParseContentLengthHeader(Bad, Length) == ContentLengthHeader::Invalid);
    }
    CHECK(Length == 7u);
    CHECK(ParseContentLengthHeader("Content-Length: 67108864", Length) == ContentLengthHeader::Valid);
}

TEST_CASE("JSON-RPC message extraction splits header frames and lines and drops bad headers", "[agent][ipc]") {
    using plana::agent::ExtractJsonRpcMessage;
    std::string Payload;
    bool UsedHeaders = false;

    std::string Buffer = "\r\ncontent-length: 4\r\nContent-Type: x\r\n\r\n{}{}{\"a\":1}\nrest";
    REQUIRE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
    CHECK(Payload == "{}{}");
    CHECK(UsedHeaders);
    REQUIRE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
    CHECK(Payload == R"({"a":1})");
    CHECK_FALSE(UsedHeaders);
    CHECK_FALSE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
    CHECK(Buffer == "rest");

    Buffer = "Content-Length: 10";
    CHECK_FALSE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
    Buffer = "Content-Length: 10\r\n\r\n{}";
    CHECK_FALSE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
    CHECK(Buffer.size() == 24u);

    for (const std::string_view BadHeaders :
         {"Content-Length: 10abc\r\n\r\n",
          "Content-Type: x\r\n\r\n",
          "Content-Length: 2\r\ncontent-length: 2\r\n\r\n"}) {
        INFO(BadHeaders);
        Buffer = std::string(BadHeaders) + "{}";
        CHECK_FALSE(ExtractJsonRpcMessage(Buffer, Payload, UsedHeaders));
        CHECK(Buffer == "{}");
    }
}

TEST_CASE("MCP stdio stops at a frame whose Content-Length is not a whole number", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    plana::agent::McpServerBridge Bridge(Dispatcher);
    const std::string PingBody = R"({"jsonrpc":"2.0","id":4,"method":"ping"})";
    std::istringstream Input("CONTENT-TYPE: x\r\nContent-Length: 10abc\r\n\r\n" + PingBody);
    std::ostringstream Output;
    Bridge.RunStreamLoop(Input, Output);
    CHECK(Output.str().find(R"("id":4)") == std::string::npos);

    const plana::core::Json ParseError = plana::test::ParseJsonText(Dispatcher.ExecuteRequestText("{not json"));
    CHECK(ParseError["error"]["code"] == -32700);
    const plana::core::Json EmptyBatch = plana::test::ParseJsonText(Dispatcher.ExecuteRequestText("[]"));
    CHECK(EmptyBatch["error"]["code"] == -32600);
    const std::string BatchText = Dispatcher.ExecuteRequestText(
        R"([{"jsonrpc":"2.0","id":1,"method":"ping"},{"jsonrpc":"2.0","id":2,"method":"ping"}])"
    );
    CHECK(BatchText.find('\n') == std::string::npos);
    CHECK(plana::test::ParseJsonText(BatchText).Size() == 2u);

    EngineRuntime.Shutdown();
}

namespace {

void TuneAnimationAndRender(plana::agent::McpServerBridge& Mcp) {
    const plana::core::Json TuneAnimation = CallMcpTool(
        Mcp,
        100,
        "tuning_patch",
        {
            {"domain", "spring_bone"},
            {"patch", {{"reference_rate_hz", 28.0}}},
        }
    );
    REQUIRE(TuneAnimation["isError"] == false);
    const plana::core::Json TuneRender = CallMcpTool(
        Mcp,
        101,
        "tuning_patch",
        {
            {"domain", "render"},
            {"patch", {{"anti_aliasing", "None"}}},
        }
    );
    REQUIRE(TuneRender["isError"] == false);
}

std::string SpawnSunGroundBoxSphereAndCamera(plana::agent::McpServerBridge& Mcp) {
    const plana::core::Quat SunRotation = plana::core::RotationFacing(-plana::core::Vec3{0.52f, 0.80f, 0.42f});
    const plana::core::Json SpawnSun = CallMcpTool(
        Mcp,
        2,
        "entity_spawn",
        {
            {"name", "Sun"},
            {"components",
             {
                 {"Transform", {{"rotation", plana::core::FieldCodec<plana::core::Quat>::ToJson(SunRotation)}}},
                 {"DirectionalLight", {{"color", {1.0, 0.98, 0.92}}, {"illuminance_lux", 27800.0}}},
             }},
        }
    );
    REQUIRE(SpawnSun["isError"] == false);

    const plana::core::Json SpawnGround = CallMcpTool(
        Mcp,
        3,
        "entity_spawn",
        {
            {"name", "GroundPlane"},
            {"components",
             {
                 {"Transform", {{"position", {0.0, 0.0, 0.0}}, {"scale", {16.0, 1.0, 16.0}}}},
                 {"Mesh", {{"mesh_asset_path", "engine://primitives/plane"}}},
                 {"MaterialOverride",
                  {{"material_asset_path", "engine://materials/checker"},
                   {"tint_color", {0.72, 0.78, 0.86, 1.0}},
                   {"uv_scale", {8.0, 8.0}}}},
             }},
        }
    );
    REQUIRE(SpawnGround["isError"] == false);

    const plana::core::Json SpawnRedBox = CallMcpTool(
        Mcp,
        4,
        "entity_spawn",
        {
            {"name", "RedBox"},
            {"components",
             {
                 {"Transform", {{"position", {-1.25, 0.65, 0.0}}, {"scale", {1.3, 1.3, 1.3}}}},
                 {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
                 {"MaterialOverride",
                  {{"material_asset_path", "engine://materials/checker"}, {"tint_color", {0.95, 0.35, 0.30, 1.0}}}},
                 {"RigidBody",
                  {{"angular_damping_per_sec", 0.0},
                   {"gravity_factor", 0.0},
                   {"initial_angular_velocity_rad_per_sec", {0.0, 1.2, 0.0}}}},
                 {"Collider", DriftCollider()},
             }},
        }
    );
    REQUIRE(SpawnRedBox["isError"] == false);

    const plana::core::Json SpawnCyanSphere = CallMcpTool(
        Mcp,
        5,
        "entity_spawn",
        {
            {"name", "CyanSphere"},
            {"components",
             {
                 {"Transform", {{"position", {1.25, 0.75, 0.0}}, {"scale", {1.5, 1.5, 1.5}}}},
                 {"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}},
                 {"MaterialOverride",
                  {{"material_asset_path", "engine://materials/checker"},
                   {"tint_color", {0.25, 0.78, 0.96, 1.0}},
                   {"uv_scale", {2.0, 1.0}}}},
             }},
        }
    );
    REQUIRE(SpawnCyanSphere["isError"] == false);

    const auto SpawnCamera = CallMcpTool(
        Mcp,
        6,
        "entity_spawn",
        {
            {"name", "AgentCamera"},
            {"components",
             {
                 {"Transform", {{"position", {0.0, 6.0, 9.0}}}},
                 {"Camera", {{"is_active", true}}},
                 {"Projection", {{"fov_y_deg", 52.0}}},
             }},
            {"look_at", {0.0, 0.5, 0.0}},
        }
    );
    REQUIRE(SpawnCamera["isError"] == false);
    return *SpawnCamera["structuredContent"]["uuid"].AsString();
}

void CheckCaptureRefusesPathsOutsideItsFolder(plana::agent::McpServerBridge& Mcp) {
    const std::filesystem::path OutsidePng = plana::test::MakeUniqueTemporaryPath("plana_outside_capture", ".png");
    for (const std::string& BadPath :
         {OutsidePng.generic_string(),
          std::string("capture/../../escape.png"),
          std::string("game://scenes/overwritten.png"),
          std::string("capture/not_an_image.scene.json")}) {
        const auto Rejected = CallMcpTool(Mcp, 80, "render_capture", {{"path", BadPath}});
        INFO("path " << BadPath);
        REQUIRE(Rejected["isError"] == true);
    }
    REQUIRE_FALSE(std::filesystem::exists(OutsidePng));
}

}  // namespace

TEST_CASE(
    "An agent fills an empty scene, moves the camera, steps and captures it over MCP",
    "[agent][mcp][render][golden][e2e]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "agent-e2e";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.Window.Width = 320;
    Config.Window.Height = 240;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    const std::filesystem::path CaptureDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_captures");
    Config.CaptureDirectory = CaptureDirectory.string();

    if (!EngineRuntime.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping GPU E2E visual test");
    }
    EngineRuntime.ClearWorldScene("agent_e2e_empty");
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 0);

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    plana::agent::McpServerBridge Mcp(Dispatcher);

    const auto InitializeResponse = Mcp.HandleMessage({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"protocolVersion", "2024-11-05"}}},
    });
    REQUIRE(InitializeResponse.Contains("result"));

    TuneAnimationAndRender(Mcp);
    const std::string CameraUuid = SpawnSunGroundBoxSphereAndCamera(Mcp);

    const auto StepResult = CallMcpTool(Mcp, 7, "sim_step", {{"frames", 10}});
    REQUIRE(StepResult["isError"] == false);
    REQUIRE(StepResult["structuredContent"]["frames_executed"] == 10);
    REQUIRE(StepResult["structuredContent"]["sim_ticks"] == 10);

    const std::filesystem::path BeforeCameraPng = CaptureDirectory / "before_cam_move.png";
    const auto CapBefore = CallMcpTool(Mcp, 8, "render_capture", {{"path", "capture/before_cam_move.png"}});
    REQUIRE(CapBefore["isError"] == false);
    REQUIRE(std::filesystem::exists(BeforeCameraPng));

    REQUIRE(plana::test::ValueOf(CapBefore["structuredContent"]["non_background_pixels"].AsU64()) > 5000);

    CheckCaptureRefusesPathsOutsideItsFolder(Mcp);
    const plana::core::Json MoveCamera = CallMcpTool(
        Mcp,
        9,
        "entity_patch",
        {
            {"uuid", CameraUuid},
            {"components",
             {
                 {"Transform", {{"position", {2.6, 2.5, 5.4}}}},
             }},
            {"look_at", {0.0, 0.55, 0.0}},
        }
    );
    REQUIRE(MoveCamera["isError"] == false);

    const plana::core::Json DrawAxes = CallMcpTool(
        Mcp,
        10,
        "debug_draw",
        {
            {"axes", {{"origin", {0.0, 0.05, 0.0}}, {"length", 1.8}}},
            {"duration_frames", 0},
        }
    );
    REQUIRE(DrawAxes["isError"] == false);

    const std::filesystem::path MovedCameraPng = CaptureDirectory / "after_cam_move.png";

    const auto CapAfterFirst =
        CallMcpTool(Mcp, 11, "render_capture", {{"path", "capture/after_cam_move.png"}, {"include_base64", true}});
    REQUIRE(CapAfterFirst["isError"] == false);
    // The picture is sent once, as the image block; the text beside it does not repeat it.
    REQUIRE_FALSE(CapAfterFirst["structuredContent"].Contains("png_base64"));
    REQUIRE(CapAfterFirst["content"].Size() == 2u);
    REQUIRE(CapAfterFirst["content"][0]["text"].AsString()->find("png_base64") == std::string::npos);
    REQUIRE(CapAfterFirst["content"][1]["type"] == "image");
    REQUIRE(CapAfterFirst["content"][1]["data"].AsString()->size() > 256);

    const plana::core::Result<plana::render::ImageRgba8> LoadedBefore = plana::render::LoadPng(BeforeCameraPng);
    const plana::core::Result<plana::render::ImageRgba8> LoadedAfter = plana::render::LoadPng(MovedCameraPng);
    REQUIRE(LoadedBefore);
    REQUIRE(LoadedAfter);
    const plana::render::ImageRgba8& ImageBefore = *LoadedBefore;
    const plana::render::ImageRgba8& ImageAfter = *LoadedAfter;
    const auto ViewpointDiff = plana::render::CompareGoldenImage(ImageBefore, ImageAfter);
    REQUIRE_FALSE(ViewpointDiff.Passed);

    const bool SoftwareRasterizer = EngineRuntime.TryGetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer;
    plana::test::CheckGoldenImage("agent_scene_320x240.png", ImageAfter, SoftwareRasterizer);

    const auto CapRepeated = CallMcpTool(Mcp, 12, "render_capture", {{"path", "capture/repeated.png"}});
    REQUIRE(CapRepeated["isError"] == false);
    const plana::core::Result<plana::render::ImageRgba8> LoadedRepeated =
        plana::render::LoadPng(CaptureDirectory / "repeated.png");
    REQUIRE(LoadedRepeated);
    plana::test::CheckGoldenImage("agent_scene_320x240.png", *LoadedRepeated, SoftwareRasterizer);

    const auto QueryResult =
        CallMcpTool(Mcp, 13, "world_query", {{"with_components", {"Transform", "Mesh"}}, {"schemas", {"Mesh"}}});
    REQUIRE(QueryResult["structuredContent"]["matched_count"] == 3);
    REQUIRE(QueryResult["structuredContent"]["schemas"].Contains("Mesh"));

    const auto PerformanceResult = CallMcpTool(Mcp, 14, "perf_inspect", plana::core::Json::MakeObject());
    REQUIRE(PerformanceResult["isError"] == false);
    const auto& Performance = PerformanceResult["structuredContent"];
    REQUIRE(Performance["cpu_stages_ms"].Contains("FrameUpdate"));
    REQUIRE(Performance["gpu"]["graphics_active"] == true);
    REQUIRE(plana::test::ValueOf(Performance["gpu"]["draw_calls"].AsU32()) >= 4);
    REQUIRE(Performance["gpu"]["debug_lines_submitted"] == 3);
    REQUIRE(Performance["validation"]["error_count"] == 0);
    REQUIRE(Performance["validation"]["warning_count"] == 0);

    const auto ValidationStats = EngineRuntime.TryGetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(ValidationStats.ErrorCount == 0);
    REQUIRE(ValidationStats.WarningCount == 0);

    EngineRuntime.Shutdown();

    std::error_code Ec;
    std::filesystem::remove_all(CaptureDirectory, Ec);
}

TEST_CASE("The command line runs several --rpc requests in order", "[agent][cli][e2e]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::string RpcSpawn =
        R"({"jsonrpc":"2.0","id":1,"method":"entity_spawn","params":{"name":"CliBox","components":{"Transform":{"position":[0,1,0]},"Mesh":{"mesh_asset_path":"engine://primitives/box"}}}})";
    const std::string RpcQuery = R"({"jsonrpc":"2.0","id":2,"method":"world_query","params":{"name":"CliBox"}})";
    const std::array<std::string_view, 4> CliRpcArgs = {
        "--rpc",
        RpcSpawn,
        "--rpc",
        RpcQuery,
    };
    REQUIRE(plana::cli::RunCli(CliRpcArgs) == 0);
}

TEST_CASE("AgentDispatcher enforces transactional entity mutations and complete MCP tool catalog", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.WorkerThreads = 1;
    REQUIRE(EngineRuntime.Initialize(Config));
    EngineRuntime.ClearWorldScene("tx_test");

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");

    const auto Tools = Commands.ListCommands();
    REQUIRE_FALSE(Tools.empty());
    std::vector<std::string> SeenNames;
    for (const auto& Specification : Tools) {
        INFO("MCP tool " << Specification.Name);
        CHECK(Specification.Name.find('.') == std::string::npos);
        CHECK(std::ranges::find(SeenNames, Specification.Name) == SeenNames.end());
        SeenNames.emplace_back(Specification.Name);
        plana::core::Json ProbeResult;
        plana::i32 ProbeCode = 0;
        std::string ProbeError;
        if (Specification.Name != "engine_quit" && Specification.Name != "scene_clear") {
            const bool Answered = plana::test::InvokeTool(
                Dispatcher,
                Specification.Name,
                plana::core::Json::MakeObject(),
                ProbeResult,
                ProbeCode,
                ProbeError
            );
            CHECK((Answered || ProbeCode != -32601));
        }
    }
    {
        plana::core::Json DottedResult;
        plana::i32 DottedCode = 0;
        std::string DottedError;
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "sim.advance",
                plana::core::Json::MakeObject(),
                DottedResult,
                DottedCode,
                DottedError
            )
        );
        CHECK(DottedCode == -32601);
        CHECK(DottedError.contains("known: sim_step, "));
        CHECK_FALSE(DottedError.contains("scene_load"));
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "subsystem_inspect",
                plana::core::Json::MakeObject(),
                DottedResult,
                DottedCode,
                DottedError
            )
        );
        CHECK(DottedCode == -32601);
        CHECK(DottedError.find("world_query") != std::string::npos);
        CHECK(DottedError.find("engine_state") != std::string::npos);
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "sim_step",
                plana::core::Json::MakeArray(),
                DottedResult,
                DottedCode,
                DottedError
            )
        );
        CHECK(DottedError == "sim_step params must be a JSON object");
    }
    std::vector<std::string> InspectTargets;
    for (const auto& Specification : Tools) {
        if (Specification.Name == "engine_state") {
            for (const auto& Item : Specification.InputSchema["properties"]["subsystem"]["enum"].Elements()) {
                if (const std::string* Target = Item.AsString()) {
                    InspectTargets.push_back(*Target);
                }
            }
        }
    }
    CHECK(std::ranges::find(InspectTargets, "asset") != InspectTargets.end());
    const plana::core::Json WorldValues = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "world_query"},
        {"params", {{"include_resources", true}, {"schemas", {"SequencePlayer"}}, {"limit", 0}}},
    });
    REQUIRE(WorldValues.Contains("result"));
    CHECK(WorldValues["result"]["resources"].Contains("spring_bone"));
    CHECK(WorldValues["result"]["schemas"].Contains("SequencePlayer"));

    const auto SpawnResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "entity_spawn"},
        {"params",
         {
             {"name", "AtomicActor"},
             {"components",
              {
                  {"Tag", {{"tag", "OriginalTag"}}},
                  {"Transform", {{"position", {1.0, 2.0, 3.0}}}},
              }},
         }},
    });
    REQUIRE(SpawnResponse.Contains("result"));
    const std::string ActorUuid = *SpawnResponse["result"]["uuid"].AsString();

    const auto BadPatchResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "entity_patch"},
        {"params",
         {
             {"uuid", ActorUuid},
             {"set_name", "MutatedNameThatMustRollback"},
             {"components",
              {
                  {"Transform", {{"position", {99.0, 99.0, 99.0}}}},
                  {"Projection", {{"fov_y_deg", "not_a_number"}}},
              }},
         }},
    });
    REQUIRE(BadPatchResponse.Contains("error"));

    const auto BadRespawn = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "entity_spawn"},
        {"params",
         {
             {"uuid", ActorUuid},
             {"name", "OverwrittenName"},
             {"components", {{"Transform", {{"position", {-50.0, 0.0, 0.0}}}}}},
             {"look_at", "invalid_vec3"},
         }},
    });
    REQUIRE(BadRespawn.Contains("error"));

    const auto QueryActor = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "world_query"},
        {"params", {{"uuid", ActorUuid}}},
    });
    REQUIRE(QueryActor["result"]["entities"].Size() == 1u);
    const auto& EntityJson = QueryActor["result"]["entities"][0];
    REQUIRE(EntityJson["name"] == "AtomicActor");
    REQUIRE(EntityJson["components"]["Tag"]["tag"] == "OriginalTag");
    for (const auto& [Tag, Expected] : {std::pair{"OriginalTag", 1u}, std::pair{"OtherTag", 0u}}) {
        const auto ByTag = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 5},
            {"method", "world_query"},
            {"params", {{"tag", Tag}, {"components", plana::core::Json::MakeArray()}}},
        });
        REQUIRE(ByTag["result"]["entities"].Size() == Expected);
        if (Expected == 1u) {
            CHECK(ByTag["result"]["entities"][0]["tag"] == "OriginalTag");
        }
    }
    REQUIRE(plana::test::ValueOf(EntityJson["components"]["Transform"]["position"][0].AsF64()) == Catch::Approx(1.0));

    EngineRuntime.Shutdown();
}

TEST_CASE("Agent IPC requires the connection token and drops HTTP requests", "[agent][ipc][security]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "ipc-auth";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    const std::filesystem::path TokenDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_tokens_auth");
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentIpcServer Server(Commands, "test");
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    const plana::u16 Port = Server.GetBoundPort();
    std::thread OwnerPump([&]() {
        Server.ServeUntilShutdown();
    });

    const std::string& Token = Server.GetAuthToken();
    REQUIRE(Token.size() == 64u);
    REQUIRE(Server.GetTokenFilePath() == plana::agent::GetAgentTokenFilePath(TokenDirectory, Port).string());
    REQUIRE(plana::agent::ReadAgentTokenFile(Server.GetTokenFilePath()) == Token);
    REQUIRE(plana::agent::AgentTokensEqual(Token, Token));
    REQUIRE_FALSE(plana::agent::AgentTokensEqual(Token, std::string(64, '0')));
    REQUIRE_FALSE(plana::agent::AgentTokensEqual(Token, ""));

    const std::string SpawnEvil = R"({"jsonrpc":"2.0","id":7,"method":"entity_spawn","params":{"name":"EvilBox"}})";

    {
        plana::agent::AgentIpcClient Wrong;
        Wrong.SetAuthToken(std::string(64, 'f'));
        const plana::core::Result<void> Rejected = Wrong.Connect(Port);
        REQUIRE_FALSE(Rejected);
        REQUIRE(Rejected.error().Message.find("rejected") != std::string::npos);
    }

    {
        plana::agent::AgentIpcClient Unauthenticated;
        REQUIRE(Unauthenticated.ConnectUnauthenticated(Port));
        const plana::core::Result<std::string> Raw = Unauthenticated.SendRawRequest(SpawnEvil);
        REQUIRE(Raw);
        const plana::core::Json Response = plana::test::ParseJsonText(*Raw);
        REQUIRE(Response["error"]["code"] == -32001);
        REQUIRE(Response["id"] == 7);
        REQUIRE_FALSE(Unauthenticated.SendRawRequest(SpawnEvil));
    }

    for (const std::string_view Prefix : {std::string_view{}, std::string_view{"\r\n"}}) {
        plana::agent::AgentIpcClient Browser;
        REQUIRE(Browser.ConnectUnauthenticated(Port));
        const std::string HttpRequest = std::string(Prefix) +
            "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://example.invalid\r\nContent-Type: "
            "text/plain\r\n\r\n" +
            SpawnEvil;
        REQUIRE_FALSE(Browser.SendRawRequest(HttpRequest));
    }
    {
        plana::agent::AgentIpcClient Oversized;
        REQUIRE(Oversized.ConnectUnauthenticated(Port));
        const std::string HugeAuth =
            R"({"jsonrpc":"2.0","id":1,"method":"agent.auth","params":{"token":")" + std::string(8192, 'a') + R"("}})";
        REQUIRE_FALSE(Oversized.SendRawRequest(HugeAuth));
    }
    {
        const std::string Claim =
            R"({"jsonrpc":"2.0","id":1,"method":"agent.auth","params":{"claim":true,"token":")" + Token + R"("}})";
        auto First = std::make_unique<plana::agent::AgentIpcClient>();
        REQUIRE(First->ConnectUnauthenticated(Port));
        const plana::core::Result<std::string> Taken = First->SendRawRequest(Claim);
        REQUIRE(Taken);
        const plana::core::Json Answer = plana::test::ParseJsonText(*Taken);
        REQUIRE(Answer["result"]["authenticated"] == true);
        REQUIRE(Answer["result"]["executable"] == plana::platform::GetCurrentExecutablePath());

        plana::agent::AgentIpcClient Second;
        REQUIRE(Second.ConnectUnauthenticated(Port));
        const plana::core::Result<std::string> Refused = Second.SendRawRequest(Claim);
        REQUIRE(Refused);
        REQUIRE(plana::test::ParseJsonText(*Refused)["error"]["code"] == -32002);

        First.reset();
        bool TakenAgain = false;
        for (plana::i32 Attempt = 0; Attempt < 100 && !TakenAgain; ++Attempt) {
            plana::agent::AgentIpcClient Next;
            REQUIRE(Next.ConnectUnauthenticated(Port));
            const plana::core::Result<std::string> Raw = Next.SendRawRequest(Claim);
            TakenAgain = Raw && plana::test::ParseJsonText(*Raw).Contains("result");
            if (!TakenAgain) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        REQUIRE(TakenAgain);
    }
    REQUIRE(plana::agent::LooksLikeHttpRequest("GET / HTTP/1.1\r\n"));
    REQUIRE(plana::agent::LooksLikeHttpRequest("\r\nOPTIONS * HTTP/1.1\r\n"));
    REQUIRE_FALSE(plana::agent::LooksLikeHttpRequest(R"({"jsonrpc":"2.0"})"));

    plana::agent::AgentIpcClient Client;
    Client.SetTokenDirectory(TokenDirectory.string());
    REQUIRE(Client.Connect(Port));
    plana::core::Json Response;
    Response = RequireCall(Client, "world_query", {{"name", "EvilBox"}});
    REQUIRE(Response["result"]["total_alive"] == 0);

    const plana::core::Json ServerInspect = Server.Inspect();
    REQUIRE(ServerInspect["auth_required"] == true);
    REQUIRE(plana::test::ValueOf(ServerInspect["rejected_connections"].AsU64()) >= 5u);

    Response = RequireCall(Client, "engine_quit", plana::core::Json::MakeObject());
    OwnerPump.join();
    Client.Disconnect();
    const std::string TokenFile = Server.GetTokenFilePath();
    Server.Stop();
    REQUIRE_FALSE(std::filesystem::exists(TokenFile));
    Engine.Shutdown();

    std::error_code Ec;
    std::filesystem::remove_all(TokenDirectory, Ec);
}

TEST_CASE("Agent IPC answers MCP over HTTP to a program that has the token", "[agent][ipc][security]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize({
        .InstanceName = "ipc-http",
        .Mode = plana::runtime::RuntimeMode::Headless,
        .Graphics = plana::runtime::GraphicsMode::Disabled,
    }));
    const plana::test::ScopedTemporaryDirectory Tokens("plana_agent_tokens_http");
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentIpcServer Server(Commands, "test");
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = Tokens.Path.string()}));
    std::thread OwnerPump([&] {
        Server.ServeUntilShutdown();
    });

    // The first line of the answer; empty when the server hangs up instead.
    const auto Request = [&](std::string_view FirstLine, std::string_view Token, std::string Body) {
        Body += '\n';  // SendRawRequest ends with one
        plana::agent::AgentIpcClient Client;
        REQUIRE(Client.ConnectUnauthenticated(Server.GetBoundPort()));
        std::string Line = Client
                               .SendRawRequest(
                                   std::format(
                                       "{} HTTP/1.1\r\nHost: 127.0.0.1\r\nauthorization: Bearer {}\r\nContent-Length: "
                                       "{}\r\n\r\n{}",
                                       FirstLine,
                                       Token,
                                       Body.size(),
                                       Body
                                   )
                               )
                               .value_or("");
        while (Line.ends_with('\r') || Line.ends_with('\n')) {
            Line.pop_back();
        }
        return Line;
    };
    const auto SpawnCall = [](std::string_view Name) {
        return std::format(
            R"({{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{{"name":"entity_spawn","arguments":{{"name":"{}"}}}}}})",
            Name
        );
    };
    const std::string& Token = Server.GetAuthToken();
    CHECK(Request("POST /mcp", Token, SpawnCall("Box")) == "HTTP/1.1 200 OK");
    CHECK(Request("POST /mcp", Token, SpawnCall(std::string(100'000, 'n'))) == "HTTP/1.1 200 OK");
    CHECK(
        Request("POST /mcp", Token, R"({"jsonrpc":"2.0","method":"notifications/initialized"})") ==
        "HTTP/1.1 202 Accepted"
    );
    CHECK(Request("GET /mcp", Token, "{}") == "HTTP/1.1 405 Method Not Allowed");
    CHECK(Request("POST /other", Token, SpawnCall("Elsewhere")) == "HTTP/1.1 404 Not Found");
    CHECK(Request("POST /mcp", std::string(64, 'f'), SpawnCall("WrongToken")).empty());
    CHECK(Request("POST /mcp", Token + "\r\nOrigin: https://example.invalid", SpawnCall("WebPage")).empty());

    plana::agent::AgentIpcClient Client;
    Client.SetTokenDirectory(Tokens.Path.string());
    REQUIRE(Client.Connect(Server.GetBoundPort()));
    const plana::core::Json World =
        RequireCall(Client, "world_query", {{"components", plana::core::Json::MakeArray()}});
    CHECK(World["result"]["total_alive"] == 2);  // Box and the long name
    CHECK(Server.Inspect()["rejected_connections"] == 2);

    RequireCall(Client, "engine_quit", plana::core::Json::MakeObject());
    OwnerPump.join();
    Client.Disconnect();
    Server.Stop();
    Engine.Shutdown();
}

TEST_CASE("Agent IPC stops while another client stays connected and idle", "[agent][ipc]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "ipc-idle-client";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    const std::filesystem::path TokenDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_tokens_idle");
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentIpcServer Server(Commands, "test");
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    std::thread OwnerPump([&]() {
        Server.ServeUntilShutdown();
    });

    plana::agent::AgentIpcClient Idle;
    Idle.SetTokenDirectory(TokenDirectory.string());
    REQUIRE(Idle.Connect(Server.GetBoundPort()));
    RequireCall(Idle, "world_query", {{"name", "Nobody"}});

    plana::agent::AgentIpcClient Quitter;
    Quitter.SetTokenDirectory(TokenDirectory.string());
    REQUIRE(Quitter.Connect(Server.GetBoundPort()));
    RequireCall(Quitter, "engine_quit", plana::core::Json::MakeObject());
    OwnerPump.join();

    // The idle client never disconnects; Stop() used to wait on its thread until it did.
    const auto StopStart = std::chrono::steady_clock::now();
    Server.Stop();
    REQUIRE(std::chrono::steady_clock::now() - StopStart < std::chrono::seconds{2});
    REQUIRE_FALSE(Server.IsRunning());

    Idle.Disconnect();
    Quitter.Disconnect();
    Engine.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(TokenDirectory, Ec);
}

TEST_CASE("Agent RPC scene paths must stay inside VFS mounts", "[agent][vfs][security]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_agent_vfs_paths");
    const std::filesystem::path Outside = plana::test::MakeUniqueTemporaryPath("plana_agent_vfs_outside");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::remove_all(Outside, Ec);
    std::filesystem::create_directories(TemporaryContent / "scenes", Ec);
    std::filesystem::create_directories(Outside, Ec);

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("vfs_paths");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Call = [&](const char* Method, const std::string& Path) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", {{"path", Path}}},
        });
    };

    const plana::core::Json Saved = Call("scene_save", "engine://scenes/agent_ok.scene.json");
    INFO(plana::core::ToCompactJsonText(Saved));
    REQUIRE(Saved.Contains("result"));
    REQUIRE(std::filesystem::exists(TemporaryContent / "scenes" / "agent_ok.scene.json"));
    REQUIRE(Call("scene_load", "engine://scenes/agent_ok.scene.json").Contains("result"));

    const std::filesystem::path OutsideScene = Outside / "outside.scene.json";
    const std::array<std::string, 5> BadWrites = {
        OutsideScene.generic_string(),
        "engine://scenes/../../outside.scene.json",
        R"(C:\Windows\outside.scene.json)",
        "//server/share/outside.scene.json",
        "file://outside.scene.json",
    };
    for (const std::string& BadPath : BadWrites) {
        const plana::core::Json Response = Call("scene_save", BadPath);
        INFO("scene_save " << BadPath << " -> " << plana::core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("error"));
    }
    REQUIRE_FALSE(std::filesystem::exists(OutsideScene));

    std::filesystem::copy_file(TemporaryContent / "scenes" / "agent_ok.scene.json", OutsideScene, Ec);
    REQUIRE(std::filesystem::exists(OutsideScene));
    const plana::core::Json LoadOutside = Call("scene_load", OutsideScene.generic_string());
    INFO(plana::core::ToCompactJsonText(LoadOutside));
    REQUIRE(LoadOutside.Contains("error"));

    REQUIRE(Engine.LoadScene(OutsideScene.generic_string()));
    REQUIRE(Engine.GetVfs().ResolveMountedWritePath(OutsideScene.generic_string()).empty());
    REQUIRE_FALSE(Engine.GetVfs().ResolveMountedWritePath("capture/shot.png").empty());

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::remove_all(Outside, Ec);
}

TEST_CASE("Agent scene_save writes authored changes, never simulated state", "[agent][scene][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_agent_scene_edits");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "scenes", Ec);

    const plana::core::Json SceneJson = {
        {"schema_version", 5},
        {"scene_name", "agent_edits"},
        {"entities",
         {
             {{"uuid", "018f3a10-0000-4000-8000-000000000001"},
              {"name", "Mover"},
              {"components",
               {{"Transform", {{"position", {0.0, 0.0, 0.0}}}},
                {"RigidBody", DriftBody({1.0, 0.0, 0.0})},
                {"Collider", DriftCollider()}}}},
             {{"uuid", "018f3a10-0000-4000-8000-000000000002"},
              {"name", "Post"},
              {"components", {{"Transform", {{"position", {0.0, 0.0, 5.0}}}}}}},
             {{"uuid", "018f3a10-0000-4000-8000-000000000003"},
              {"name", "Crate"},
              {"components", {{"Transform", {{"position", {0.0, 0.0, 9.0}}}}, {"Tag", {{"tag", "crate"}}}}}},
         }},
    };
    {
        std::ofstream Out(TemporaryContent / "scenes" / "edits.scene.json");
        Out << plana::core::ToCanonicalJsonText(SceneJson);
    }

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.InitialScenePath = "engine://scenes/edits.scene.json";
    Config.DeterministicClock = true;
    REQUIRE(Engine.Initialize(Config));

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        INFO(Method << " " << plana::core::ToCompactJsonText(Params));
        REQUIRE(plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error));
        return Result;
    };
    const auto ReadSaved = [&TemporaryContent](const char* FileName) {
        return plana::test::ReadJsonFile(TemporaryContent / "scenes" / FileName);
    };
    const auto FindSaved = [](const plana::core::Json& Root, std::string_view Name) -> const plana::core::Json* {
        for (const plana::core::Json& Entry : Root["entities"].Elements()) {
            if (Entry.StringOr("name") == Name) {
                return &Entry;
            }
        }
        return nullptr;
    };

    Invoke(
        "entity_spawn",
        {{"name", "Lamp"},
         {"uuid", "018f3a10-0000-4000-8000-000000000004"},
         {"components",
          {{"Transform", {{"position", {3.0, 0.0, 0.0}}}},
           {"RigidBody", DriftBody({0.0, 2.0, 0.0})},
           {"Collider", DriftCollider()}}}}
    );
    Invoke(
        "entity_patch",
        {{"uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "Post")},
         {"components", {{"Transform", {{"position", {2.0, 0.0, 5.0}}}}}}}
    );
    Invoke(
        "entity_patch",
        {{"uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "Crate")}, {"remove_components", {"Tag"}}}
    );
    Invoke("sim_step", {{"frames", 30}});

    plana::world::World& LiveWorld = Engine.GetWorld();
    const auto* MoverTransform =
        LiveWorld.TryGet<plana::world::TransformComponent>(LiveWorld.FindEntityByName("Mover"));
    REQUIRE(MoverTransform != nullptr);
    REQUIRE(MoverTransform->Position.X > 0.1);

    const plana::core::Json SaveResult = Invoke("scene_save", {{"path", "engine://scenes/edits.scene.json"}});
    CHECK(SaveResult["skipped_uuids"].IsEmpty());
    CHECK(Engine.GetSceneEdits().IsEmpty());
    const plana::core::Json Saved = ReadSaved("edits.scene.json");
    REQUIRE(Saved["entities"].Size() == 4u);
    const plana::core::Json* Mover = FindSaved(Saved, "Mover");
    const plana::core::Json* Post = FindSaved(Saved, "Post");
    const plana::core::Json* Crate = FindSaved(Saved, "Crate");
    const plana::core::Json* Lamp = FindSaved(Saved, "Lamp");
    REQUIRE((Mover != nullptr && Post != nullptr && Crate != nullptr && Lamp != nullptr));
    CHECK_FALSE((*Mover)["components"]["Transform"].Contains("position"));
    CHECK((*Post)["components"]["Transform"]["position"] == plana::core::Json{2.0, 0.0, 5.0});
    CHECK_FALSE((*Crate)["components"].Contains("Tag"));
    CHECK((*Lamp)["components"]["Transform"]["position"] == plana::core::Json{3.0, 0.0, 0.0});

    Invoke("entity_despawn", {{"uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "Lamp")}});
    Invoke("scene_save", {{"path", "engine://scenes/edits_copy.scene.json"}});
    CHECK_FALSE(Engine.GetSceneEdits().IsEmpty());
    CHECK(FindSaved(ReadSaved("edits_copy.scene.json"), "Lamp") == nullptr);
    CHECK(FindSaved(ReadSaved("edits.scene.json"), "Lamp") != nullptr);

    const plana::world::EntityId Unrecorded = LiveWorld.Spawn("SpawnedByGame");
    LiveWorld.AddOrReplace<plana::world::TransformComponent>(Unrecorded);
    Invoke(
        "entity_patch",
        {{"uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "SpawnedByGame")},
         {"components", {{"Transform", {{"position", {1.0, 1.0, 1.0}}}}}}}
    );
    const plana::core::Json SkipResult = Invoke("scene_save", {{"path", "engine://scenes/edits.scene.json"}});
    CHECK(SkipResult["skipped_uuids"].Size() == 1u);
    CHECK(FindSaved(ReadSaved("edits.scene.json"), "SpawnedByGame") == nullptr);
    CHECK(FindSaved(ReadSaved("edits.scene.json"), "Lamp") == nullptr);

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
}

TEST_CASE("Agent entity edits refuse derived or broken Transform parenting", "[agent][scene][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("parenting");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& OutError) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        OutError.clear();
        return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, OutError);
    };
    constexpr const char* ParentUuid = "018f3a10-0000-4000-8000-0000000000a1";
    constexpr const char* ChildUuid = "018f3a10-0000-4000-8000-0000000000a2";
    std::string Error;

    REQUIRE(Invoke(
        "entity_spawn",
        {{"name", "Parent"}, {"uuid", ParentUuid}, {"components", {{"Transform", plana::core::Json::MakeObject()}}}},
        Error
    ));
    REQUIRE(Invoke(
        "entity_spawn",
        {{"name", "Child"},
         {"uuid", ChildUuid},
         {"components", {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", ParentUuid}}}}}},
        Error
    ));
    INFO(Error);
    CHECK(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"Transform", {{"position", {0.0, 2.0, 0.0}}}}}}},
        Error
    ));

    CHECK_FALSE(Invoke("entity_patch", {{"uuid", ChildUuid}, {"look_at", {0.0, 0.0, 10.0}}}, Error));

    // look_at aims from where the entity stands, not from the origin.
    REQUIRE(Invoke(
        "entity_patch",
        {{"uuid", ParentUuid},
         {"components", {{"Transform", {{"position", {5.0, 0.0, 0.0}}}}}},
         {"look_at", {5.0, 0.0, 10.0}}},
        Error
    ));
    const plana::core::Uuid ParentId = plana::test::ValueOf(plana::core::Uuid::Parse(ParentUuid));
    const plana::core::Vec3 Facing =
        Engine.GetWorld()
            .Get<plana::world::TransformComponent>(Engine.GetWorld().FindEntityByUuid(ParentId))
            .GetForward();
    CHECK(Facing.x == Catch::Approx(0.0f).margin(1e-4f));
    CHECK(Facing.z == Catch::Approx(1.0f).margin(1e-4f));

    CHECK_FALSE(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"RigidBody", plana::core::Json::MakeObject()}}}},
        Error
    ));
    CHECK(Error.find("RigidBody") != std::string::npos);

    CHECK_FALSE(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"ChildOf", {{"parent", "018f3a10-0000-4000-8000-0000000000ff"}}}}}},
        Error
    ));
    CHECK_FALSE(
        Invoke("entity_patch", {{"uuid", ChildUuid}, {"components", {{"ChildOf", {{"parent", ChildUuid}}}}}}, Error)
    );
    CHECK_FALSE(
        Invoke("entity_patch", {{"uuid", ParentUuid}, {"components", {{"ChildOf", {{"parent", ChildUuid}}}}}}, Error)
    );
    CHECK(Error.find("cycle") != std::string::npos);

    CHECK(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"ChildOf", {{"parent", "00000000-0000-0000-0000-000000000000"}}}}}},
        Error
    ));
    CHECK(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"Transform", {{"position", {5.0, 0.0, 0.0}}}}}}},
        Error
    ));

    Engine.Shutdown();
}

TEST_CASE("Agent entity targets are a uuid, never a name or an EntityId", "[agent][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("targets");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& OutError) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        OutError.clear();
        return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, OutError);
    };
    constexpr const char* CrateUuid = "018f3a10-0000-4000-8000-0000000000b1";
    std::string Error;
    REQUIRE(Invoke("entity_spawn", {{"name", "Crate"}, {"uuid", CrateUuid}}, Error));

    CHECK_FALSE(Invoke("entity_patch", {{"name", "Crate"}, {"set_name", "x"}}, Error));
    CHECK_FALSE(Invoke("entity_inspect", {{"name", "Crate"}}, Error));
    CHECK_FALSE(Invoke("entity_despawn", {{"name", "Crate"}}, Error));
    CHECK_FALSE(Invoke("entity_patch", {{"entity_id", 1}, {"set_name", "x"}}, Error));
    CHECK(Error.find("entity_id") != std::string::npos);
    CHECK(Invoke("entity_patch", {{"uuid", CrateUuid}, {"set_name", "Found"}}, Error));
    CHECK(Engine.GetWorld().FindEntityByName("Found").IsValid());

    CHECK(Invoke("entity_inspect", {{"uuid", "Found"}}, Error));
    CHECK_FALSE(Invoke("entity_inspect", {{"uuid", "Nobody"}}, Error));
    CHECK(Error.contains("'Nobody' is neither a uuid nor the name of an entity"));
    REQUIRE(Invoke("entity_spawn", {{"name", "Found"}}, Error));
    CHECK_FALSE(Invoke("entity_despawn", {{"uuid", "Found"}}, Error));
    CHECK(Error.contains("2 entities are named 'Found'"));
    CHECK(Error.contains(CrateUuid));
    CHECK_FALSE(Invoke("entity_inspect", {{"uuid", "018f3a10-0000-4000-8000-0000000000b9"}}, Error));
    CHECK(Error.find("no alive entity") != std::string::npos);

    Engine.Shutdown();
}

TEST_CASE("entity_spawn without a uuid gives a random one, not the game's seeded sequence", "[agent]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    std::vector<std::string> SpawnedUuids;
    for (plana::i32 Session = 0; Session < 2; ++Session) {
        plana::runtime::Runtime Engine;
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        REQUIRE(Engine.Initialize(Config));
        Engine.ClearWorldScene("random_uuid");

        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        REQUIRE(plana::test::InvokeTool(Dispatcher, "entity_spawn", {{"name", "Crate"}}, Result, ErrorCode, Error));
        const std::string Spawned = Result.StringOr("uuid");
        const plana::core::Uuid Parsed = plana::test::ValueOf(plana::core::Uuid::Parse(Spawned));
        CHECK(Parsed != plana::core::Uuid::FromSeed(Engine.GetWorld().GetDeterministicSeed(), 1u));
        SpawnedUuids.push_back(Spawned);
        Engine.Shutdown();
    }
    CHECK(SpawnedUuids[0] != SpawnedUuids[1]);
}

TEST_CASE("Agent RPC params outside the tool schema are refused, not ignored", "[agent][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("params");

    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& OutError) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        OutError.clear();
        return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, OutError);
    };
    std::string Error;
    REQUIRE(Invoke("entity_spawn", {{"name", "Crate"}}, Error));

    CHECK_FALSE(Invoke("world_query", {{"with_component", {"Transform"}}}, Error));
    CHECK(Error.find("'with_component'") != std::string::npos);
    CHECK(Error.find("with_components") != std::string::npos);
    CHECK(Invoke("world_query", {{"with_components", {"Transform"}}}, Error));

    CHECK_FALSE(Invoke("sim_step", {{"frames", 1}, {"observe", {{"entity", true}}}}, Error));
    CHECK(Error.find("SimStepParams.observe") != std::string::npos);
    CHECK_FALSE(Invoke("sim_step", {{"frames", "1"}}, Error));
    CHECK(Error.find("SimStepParams.frames") != std::string::npos);
    CHECK_FALSE(Invoke("sim_set_speed", {{"speed", 9.0}}, Error));
    CHECK_FALSE(Invoke("perf_inspect", {{"anything", 1}}, Error));

    for (const plana::agent::EditorCommand& Tool : Commands.ListCommands()) {
        INFO("tool " << Tool.Name);
        CHECK(Tool.InputSchema["additionalProperties"] == false);
    }
    CHECK_FALSE(Invoke("tuning_patch", {{"domain", "render"}, {"exposure_compensation_ev", 1.0}}, Error));
    CHECK_FALSE(Invoke("tuning_patch", {{"domain", "render"}, {"patch", {{"no_such_field", 1.0}}}}, Error));
    CHECK(Error.find("no_such_field") != std::string::npos);

    Engine.Shutdown();
}

namespace {

struct AgentSceneFixture {
    std::filesystem::path TemporaryContent;
    plana::runtime::Runtime Engine;

    explicit AgentSceneFixture(const char* TemporaryName)
        : TemporaryContent(plana::test::MakeUniqueTemporaryPath(TemporaryName)) {
        std::error_code Ec;
        std::filesystem::remove_all(TemporaryContent, Ec);
        std::filesystem::create_directories(TemporaryContent / "scenes", Ec);
        const plana::core::Json SceneJson = {
            {"schema_version", 5},
            {"scene_name", "agent"},
            {"entities",
             {
                 {{"uuid", "018f3a10-0000-4000-8000-0000000000c1"},
                  {"name", "Mover"},
                  {"components",
                   {{"Transform", {{"position", {0.0, 0.0, 0.0}}}},
                    {"RigidBody", DriftBody({1.0, 0.0, 0.0})},
                    {"Collider", DriftCollider()}}}},
                 {{"uuid", "018f3a10-0000-4000-8000-0000000000c2"},
                  {"name", "Post"},
                  {"components", {{"Transform", {{"position", {0.0, 0.0, 5.0}}}}}}},
             }},
        };
        std::ofstream Out(TemporaryContent / "scenes" / "agent.scene.json");
        Out << plana::core::ToCanonicalJsonText(SceneJson);
    }

    ~AgentSceneFixture() {
        Engine.Shutdown();
        std::error_code Ec;
        std::filesystem::remove_all(TemporaryContent, Ec);
    }

    AgentSceneFixture(const AgentSceneFixture&) = delete;
    AgentSceneFixture& operator=(const AgentSceneFixture&) = delete;
    AgentSceneFixture(AgentSceneFixture&&) = delete;
    AgentSceneFixture& operator=(AgentSceneFixture&&) = delete;

    [[nodiscard]] bool Start() {
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = TemporaryContent.generic_string();
        Config.InitialScenePath = "engine://scenes/agent.scene.json";
        Config.DeterministicClock = true;
        return Engine.Initialize(Config).has_value();
    }

    [[nodiscard]] plana::core::Json ReadSaved() const {
        return plana::test::ReadJsonFile(TemporaryContent / "scenes" / "agent.scene.json");
    }
};

[[nodiscard]] const plana::core::Json* FindSavedEntity(const plana::core::Json& Root, std::string_view Name) {
    for (const plana::core::Json& Entry : Root["entities"].Elements()) {
        if (Entry.StringOr("name") == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace

TEST_CASE("Agent edits after ticks save only the fields the agent changed", "[agent][scene][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_changed_fields");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        const auto TryInvoke =
            [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& Error) {
                plana::core::Json Result;
                plana::i32 ErrorCode = 0;
                Error.clear();
                return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
            };
        std::string Error;

        TryInvoke("sim_step", {{"frames", 30}}, Error);

        CHECK_FALSE(TryInvoke(
            "entity_spawn",
            {{"uuid", "018f3a10-0000-4000-8000-0000000000c1"}, {"components", {{"Tag", {{"tag", "respawned"}}}}}},
            Error
        ));
        CHECK(Error.find("entity_patch") != std::string::npos);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        REQUIRE(TryInvoke(
            "entity_spawn",
            {{"name", "Lamp"},
             {"uuid", "018f3a10-0000-4000-8000-0000000000c3"},
             {"components",
              {{"Transform", {{"position", {3.0, 0.0, 0.0}}}},
               {"RigidBody", DriftBody({0.0, 2.0, 0.0})},
               {"Collider", DriftCollider()}}}},
            Error
        ));
        TryInvoke("sim_step", {{"frames", 30}}, Error);
        REQUIRE(TryInvoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Lamp")},
             {"components", {{"Transform", {{"scale", {2.0, 2.0, 2.0}}}}}}},
            Error
        ));

        REQUIRE(TryInvoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Mover")},
             {"components", {{"RigidBody", {{"initial_linear_velocity_mps", {2.0, 0.0, 0.0}}}}}}},
            Error
        ));

        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId PostEntity = LiveWorld.FindEntityByName("Post");
        LiveWorld.AddOrReplace<plana::physics::ColliderComponent>(PostEntity);
        auto& GameAdded = LiveWorld.AddOrReplace<plana::physics::RigidBodyComponent>(PostEntity);
        GameAdded.GravityFactor = 0.0f;
        GameAdded.LinearDampingPerSec = 0.0f;
        GameAdded.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 4.0f};
        TryInvoke("sim_step", {{"frames", 10}}, Error);
        REQUIRE(TryInvoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"RigidBody", {{"enabled", false}}}}}},
            Error
        ));

        REQUIRE(TryInvoke("scene_save", {{"path", "engine://scenes/agent.scene.json"}}, Error));
        const plana::core::Json Saved = Fixture.ReadSaved();
        const plana::core::Json* Mover = FindSavedEntity(Saved, "Mover");
        const plana::core::Json* Post = FindSavedEntity(Saved, "Post");
        const plana::core::Json* Lamp = FindSavedEntity(Saved, "Lamp");
        REQUIRE((Mover != nullptr && Post != nullptr && Lamp != nullptr));
        CHECK_FALSE((*Mover)["components"]["Transform"].Contains("position"));
        CHECK((*Mover)["components"]["RigidBody"]["initial_linear_velocity_mps"] == plana::core::Json{2.0, 0.0, 0.0});
        CHECK((*Lamp)["components"]["Transform"]["position"] == plana::core::Json{3.0, 0.0, 0.0});
        CHECK((*Lamp)["components"]["Transform"]["scale"] == plana::core::Json{2.0, 2.0, 2.0});
        CHECK((*Post)["components"]["Transform"]["position"] == plana::core::Json{0.0, 0.0, 5.0});
        CHECK((*Post)["components"]["RigidBody"] == plana::core::Json{{"enabled", false}});
    }
}

TEST_CASE("Agent tool kinds: only edit tools record scene changes", "[agent][scene][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_tool_kinds");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");

        std::vector<std::string> EditTools;
        for (const plana::agent::EditorCommand& Specification : Commands.ListCommands()) {
            const std::string Tag = std::format("[{}:", plana::agent::EditorCommandKindToString(Specification.Kind));
            INFO(Specification.Name);
            CHECK(Specification.Description.find(Tag) != std::string::npos);
            if (Specification.Kind == plana::agent::EditorCommandKind::Edit) {
                EditTools.emplace_back(Specification.Name);
            }
        }
        CHECK(
            EditTools ==
            std::vector<std::string>{
                "entity_spawn",
                "prefab_spawn",
                "prefab_create",
                "prefab_unpack",
                "prefab_create_variant",
                "entity_patch",
                "entity_duplicate",
                "entity_paste",
                "entity_despawn",
                "scene_discard"
            }
        );

        const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params) {
            plana::core::Json Result;
            plana::i32 ErrorCode = 0;
            std::string Error;
            INFO(Method << " " << plana::core::ToCompactJsonText(Params) << " -> " << Error);
            REQUIRE(plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error));
            return Result;
        };
        Invoke("world_query", plana::core::Json::MakeObject());
        Invoke("engine_state", {{"subsystem", "world"}});
        Invoke("perf_inspect", plana::core::Json::MakeObject());
        Invoke("world_query", {{"include_resources", true}, {"limit", 0}});
        Invoke("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", 28.0}}}});
        Invoke("debug_draw", {{"axes", {{"origin", {0.0, 0.0, 0.0}}, {"length", 1.0}}}});
        Invoke("sim_step", {{"frames", 5}});
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        Invoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"Tag", {{"tag", "edited"}}}}}}
        );
        CHECK_FALSE(Fixture.Engine.GetSceneEdits().IsEmpty());
        const plana::core::Json Cleared = Invoke("scene_clear", plana::core::Json::MakeObject());
        CHECK(Cleared["cleared"] == true);
        CHECK(Cleared["alive_entities"] == 0u);
        CHECK(Fixture.Engine.GetWorld().GetSceneName() == "empty");
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());
    }
}

TEST_CASE("navigation_bake saves the static scene for the next load", "[agent][navigation]") {
    const plana::test::ScopedConsoleSilence Quiet;
    AgentSceneFixture Fixture("plana_navigation_cook");
    auto Scene = Fixture.ReadSaved();
    Scene["entities"][1]["components"]["Collider"] = plana::core::Json{{"half_extents_m", {5.0, 0.1, 5.0}}};
    Scene["entities"][1]["components"]["NavigationSurface"] = plana::core::Json::MakeObject();
    std::ofstream(Fixture.TemporaryContent / "scenes" / "agent.scene.json") << plana::core::ToCanonicalJsonText(Scene);
    REQUIRE(Fixture.Start());
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    plana::core::Json Result;
    plana::i32 Code = 0;
    std::string Error;
    const auto Bake = [&] {
        return plana::test::InvokeTool(
            Dispatcher,
            "navigation_bake",
            plana::core::Json::MakeObject(),
            Result,
            Code,
            Error
        );
    };
    CHECK_FALSE(Bake());
    REQUIRE(Fixture.Engine.StepFrames(1) == 1u);
    REQUIRE(Bake());
    REQUIRE(Result.Contains("path"));
    const auto* Service = Fixture.Engine.GetWorld().TryGetResource<plana::navigation::NavigationState>();
    REQUIRE(Service);
    REQUIRE(Service->TryGetMesh());
    CHECK(Service->TryGetMesh()->GetRebuiltTileCount() > 0u);
    REQUIRE(Fixture.Engine.LoadScene("engine://scenes/agent.scene.json"));
    REQUIRE(Fixture.Engine.StepFrames(1) == 1u);
    REQUIRE(Service->TryGetMesh());
    CHECK(Service->TryGetMesh()->GetRebuiltTileCount() == 0u);
}

TEST_CASE("scene_reload restarts the loaded scene from its file", "[agent][scene]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_scene_reload");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const auto TryInvoke =
            [&Dispatcher](std::string_view Method, const plana::core::Json& Params, plana::core::Json& Result) {
                plana::i32 ErrorCode = 0;
                std::string Error;
                return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
            };
        const auto MoverX = [&LiveWorld] {
            const auto* Mover = LiveWorld.TryGet<plana::world::TransformComponent>(LiveWorld.FindEntityByName("Mover"));
            REQUIRE(Mover != nullptr);
            return Mover->Position.X;
        };
        plana::core::Json Result;

        REQUIRE(TryInvoke("sim_step", {{"frames", 30}}, Result));
        REQUIRE(MoverX() > 0.1);
        REQUIRE(TryInvoke("entity_spawn", {{"name", "Extra"}}, Result));
        REQUIRE(TryInvoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"Tag", {{"tag", "edited"}}}}}},
            Result
        ));
        REQUIRE(LiveWorld.GetAliveEntityCount() == 4u);

        REQUIRE(TryInvoke("scene_reload", plana::core::Json::MakeObject(), Result));
        CHECK(Result["reloaded"] == true);
        CHECK(Result["path"] == "engine://scenes/agent.scene.json");
        CHECK(Result["alive_entities"] == 3u);
        CHECK(Result["discarded_edited_entities"] == 2u);
        CHECK(MoverX() == 0.0);
        CHECK_FALSE(LiveWorld.FindEntityByName("Extra").IsValid());
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        REQUIRE(TryInvoke("sim_step", {{"frames", 30}}, Result));
        CHECK(MoverX() > 0.1);

        REQUIRE(TryInvoke("scene_clear", plana::core::Json::MakeObject(), Result));
        CHECK_FALSE(TryInvoke("scene_reload", plana::core::Json::MakeObject(), Result));
    }
}

TEST_CASE("engine_rebuild_restart only works when the Editor AI chat can carry it out", "[agent][ai_chat]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_rebuild_restart");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher ChatDispatcher(Commands, "chat");
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::agent::RebuildRestartSwitch& Switch = Commands.GetRebuildRestartSwitch();
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "engine_rebuild_restart",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Error.find("Editor AI chat") != std::string::npos);
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "engine_rebuild_restart",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK_FALSE(Switch.TakeRequest());

        Switch.SetAvailable(true);
        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "engine_rebuild_restart",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["restart_scheduled"] == true);
        CHECK(Switch.TakeRequest());
        CHECK_FALSE(Switch.TakeRequest());  // taken once
        REQUIRE(
            plana::test::InvokeTool(
                ChatDispatcher,
                "engine_rebuild_restart",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        Switch.SetAvailable(false);
        CHECK_FALSE(Switch.TakeRequest());
        const std::array<std::string_view, 4> CliArgs = {"--agent-port", "0", "--frames", "1"};
        CHECK(plana::cli::RunCli(CliArgs) == 0);
        CHECK_FALSE(Commands.IsQuitRequested());  // the chat host quits after the AI's reply, not the command

        const std::vector<plana::agent::EditorCommand>& Tools = Commands.ListCommands();
        CHECK(std::ranges::any_of(Tools, [](const plana::agent::EditorCommand& Tool) {
            return Tool.Name == "engine_rebuild_restart" && Tool.Kind == plana::agent::EditorCommandKind::Control;
        }));
        CHECK(std::ranges::all_of(Tools, [](const plana::agent::EditorCommand& Tool) {
            return Tool.Run != nullptr;
        }));
        std::vector<std::string_view> Names(Tools.size());
        std::ranges::transform(Tools, Names.begin(), &plana::agent::EditorCommand::Name);
        std::ranges::sort(Names);
        CHECK(std::ranges::adjacent_find(Names) == Names.end());
    }
}

TEST_CASE("The same agent command sequence reproduces the same world", "[agent][determinism]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const auto Run = [](const char* TemporaryName) {
        AgentSceneFixture Fixture(TemporaryName);
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        const plana::core::Json Script = plana::core::Json::MakeArray({
            {{"method", "entity_spawn"},
             {"params",
              {{"name", "Lamp"},
               {"uuid", "018f3a10-0000-4000-8000-0000000000d1"},
               {"components",
                {{"Transform", {{"position", {3.0, 0.0, 0.0}}}},
                 {"RigidBody", {{"gravity_factor", 0.0}, {"initial_angular_velocity_rad_per_sec", {0.0, 1.5, 0.0}}}},
                 {"Collider", DriftCollider()}}}}}},
            {{"method", "sim_step"},
             {"params", {{"frames", 20}, {"inputs", {{{"move_axis", {0.5, 1.0}}, {"repeat", 20}}}}}}},
            {{"method", "entity_patch"},
             {"params",
              {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Mover")},
               {"components", {{"RigidBody", {{"initial_linear_velocity_mps", {0.0, 0.0, -3.0}}}}}}}}},
            {{"method", "sim_step"}, {"params", {{"frames", 25}}}},
            {{"method", "entity_patch"},
             {"params",
              {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")}, {"look_at", {1.0, 2.0, 3.0}}}}},
            {{"method", "sim_step"}, {"params", {{"frames", 15}}}},
        });
        for (const plana::core::Json& Step : Script.Elements()) {
            plana::core::Json Result;
            plana::i32 ErrorCode = 0;
            std::string Error;
            INFO(plana::core::ToCompactJsonText(Step) << " -> " << Error);
            REQUIRE(
                plana::test::InvokeTool(
                    Dispatcher,
                    *Step["method"].AsString(),
                    Step["params"],
                    Result,
                    ErrorCode,
                    Error
                )
            );
        }
        plana::core::Json Final;
        plana::i32 ErrorCode = 0;
        std::string Error;
        REQUIRE(
            plana::test::InvokeTool(Dispatcher, "world_query", plana::core::Json::MakeObject(), Final, ErrorCode, Error)
        );
        return std::make_pair(plana::core::ToCompactJsonText(Final), Fixture.Engine.GetStats().SimTicksExecuted);
    };

    const auto First = Run("plana_agent_replay_a");
    const auto Second = Run("plana_agent_replay_b");
    CHECK(First.second == Second.second);
    CHECK(First.first == Second.first);
}

TEST_CASE("Undo journal takes back one AI turn of edits, not simulation progress", "[agent][ai_chat][undo]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_undo_turn");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::agent::UndoStack& Undo = Commands.GetUndoStack();
        const plana::agent::EditSource Session = plana::agent::EditSource::Agent("test");
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params) {
            plana::core::Json Result;
            plana::i32 ErrorCode = 0;
            std::string Error;
            INFO(Method << " " << plana::core::ToCompactJsonText(Params) << " -> " << Error);
            REQUIRE(plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error));
            return Result;
        };
        const auto Find = [&LiveWorld](std::string_view Name) {
            return LiveWorld.FindEntityByName(Name);
        };
        const auto PositionOf = [&LiveWorld](plana::world::EntityId Entity) {
            const auto* Transform = LiveWorld.TryGet<plana::world::TransformComponent>(Entity);
            REQUIRE(Transform != nullptr);
            return Transform->Position;
        };
        const plana::world::EntityId Post = Find("Post");
        const plana::world::EntityId Mover = Find("Mover");
        const auto ReferenceRate = [&LiveWorld]() {
            return LiveWorld.GetTuning<plana::anim::SpringBoneTuningParams>().ReferenceRateHz;
        };
        const plana::f32 ReferenceRateBefore = ReferenceRate();

        plana::u64 Turn = Undo.BeginGroup(Session);
        Invoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"Transform", {{"position", {1.0, 2.0, 3.0}}}}}}}
        );
        Invoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"Tag", {{"tag", "edited"}}}}}}
        );
        Invoke("entity_spawn", {{"name", "Extra"}});
        Invoke(
            "tuning_patch",
            {{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", ReferenceRateBefore + 5.0}}}}
        );
        Invoke("sim_step", {{"frames", 30}});
        Undo.EndGroup(Session);
        CHECK(Undo.HasStepOf(Turn));
        const plana::agent::UndoSummary Summary = Undo.TryGetNextUndo()->Summarize(Fixture.Engine);
        CHECK(Summary.EntityCount == 2u);
        CHECK(Summary.TuningDomainCount == 1u);
        CHECK_FALSE(Summary.SceneReplaced);
        const double MoverXAfterTurn = PositionOf(Mover).X;
        REQUIRE(MoverXAfterTurn > 0.1);

        const plana::agent::UndoResult Undone = Undo.Undo(Fixture.Engine);
        CHECK(Undone.Problems.empty());
        CHECK(Undone.EntitiesRestored == 1u);
        CHECK(Undone.EntitiesRemoved == 1u);
        CHECK(Undone.TuningFieldsRestored == std::vector<std::string>{"spring_bone.reference_rate_hz"});
        CHECK(PositionOf(Post).X == 0.0);
        CHECK(PositionOf(Post).Z == 5.0);
        CHECK_FALSE(LiveWorld.Has<plana::world::TagComponent>(Post));
        CHECK_FALSE(Find("Extra").IsValid());
        CHECK(ReferenceRate() == ReferenceRateBefore);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());
        CHECK(PositionOf(Mover).X == MoverXAfterTurn);  // simulation progress stays
        CHECK(Undo.GetSteps().empty());

        Turn = Undo.BeginGroup(Session);
        Invoke("entity_despawn", {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")}});
        Invoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Mover")},
             {"remove_components", {"RigidBody"}}}
        );
        Undo.EndGroup(Session);
        CHECK(Undo.HasStepOf(Turn));
        REQUIRE_FALSE(Find("Post").IsValid());
        REQUIRE(LiveWorld.TryGet<plana::physics::RigidBodyComponent>(Mover) == nullptr);
        CHECK(Undo.Undo(Fixture.Engine).Problems.empty());
        const plana::world::EntityId RestoredPost = Find("Post");
        REQUIRE(RestoredPost.IsValid());
        CHECK(LiveWorld.GetUuid(RestoredPost).ToString() == "018f3a10-0000-4000-8000-0000000000c2");
        CHECK(PositionOf(RestoredPost).Z == 5.0);
        const auto* Body = LiveWorld.TryGet<plana::physics::RigidBodyComponent>(Mover);
        REQUIRE(Body != nullptr);
        CHECK(Body->InitialLinearVelocityMps.x == 1.0f);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        const plana::world::EntityId PostChild = LiveWorld.Spawn("PostLamp");
        LiveWorld.AddOrReplace<plana::world::TransformComponent>(PostChild);
        LiveWorld.AddOrReplace<plana::world::ChildOfComponent>(
            PostChild,
            plana::world::ChildOfComponent{.Parent = LiveWorld.MakeRef(RestoredPost)}
        );
        const plana::core::Uuid PostChildUuid = LiveWorld.GetUuid(PostChild);
        Turn = Undo.BeginGroup(Session);
        const plana::core::Json DespawnResult =
            Invoke("entity_despawn", {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")}});
        Undo.EndGroup(Session);
        CHECK(Undo.HasStepOf(Turn));
        CHECK(
            DespawnResult["despawned_uuids"] ==
            plana::core::Json{"018f3a10-0000-4000-8000-0000000000c2", PostChildUuid.ToString()}
        );
        REQUIRE_FALSE(LiveWorld.FindEntityByUuid(PostChildUuid).IsValid());
        CHECK(Undo.Undo(Fixture.Engine).Problems.empty());
        const plana::world::EntityId RestoredChild = LiveWorld.FindEntityByUuid(PostChildUuid);
        REQUIRE(RestoredChild.IsValid());
        CHECK(
            LiveWorld.Get<plana::world::ChildOfComponent>(RestoredChild).Parent.Id == LiveWorld.GetUuid(Find("Post"))
        );
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        Turn = Undo.BeginGroup(Session);
        Invoke("world_query", plana::core::Json::MakeObject());
        Undo.EndGroup(Session);
        CHECK_FALSE(Undo.HasStepOf(Turn));

        Turn = Undo.BeginGroup(Session);
        Invoke(
            "entity_patch",
            {{"uuid", plana::test::UuidOfNamed(Fixture.Engine.GetWorld(), "Post")},
             {"components", {{"Tag", {{"tag", "before reload"}}}}}}
        );
        Invoke("scene_reload", plana::core::Json::MakeObject());
        Undo.EndGroup(Session);
        CHECK(Undo.HasStepOf(Turn));
        CHECK(Undo.TryGetNextUndo()->Summarize(Fixture.Engine).SceneReplaced);
        CHECK_FALSE(Undo.Undo(Fixture.Engine).Problems.empty());
    }
}

template <typename Registry>
concept RunsWithoutSource =
    requires(Registry& Commands, const plana::core::Json& Params) { Commands.Invoke("entity_spawn", Params); };
static_assert(!RunsWithoutSource<plana::agent::EditorCommandRegistry>, "a command must say who runs it");

TEST_CASE("The Editor and agent sessions share one command registry that tells them apart", "[agent][undo]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    AgentSceneFixture Fixture("plana_agent_edit_source");
    REQUIRE(Fixture.Start());
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    plana::agent::UndoStack& Undo = Commands.GetUndoStack();
    const plana::agent::EditSource Session = plana::agent::EditSource::Agent("chat");
    const plana::world::World& LiveWorld = Fixture.Engine.GetWorld();

    plana::u64 Turn = Undo.BeginGroup(Session);
    REQUIRE(Commands.Invoke("entity_spawn", {{"name", "ByPerson"}}, plana::agent::EditSource::Human()));
    plana::agent::AgentDispatcher Other(Commands, "other");
    REQUIRE(Other.InvokeMethod("entity_spawn", {{"name", "ByOther"}}));
    Undo.EndGroup(Session);
    CHECK_FALSE(Undo.HasStepOf(Turn));

    plana::agent::AgentDispatcher Chat(Commands, "chat");
    Turn = Undo.BeginGroup(Session);
    REQUIRE(Chat.InvokeMethod("entity_spawn", {{"name", "ByChat"}}));
    Undo.EndGroup(Session);
    CHECK(Undo.HasStepOf(Turn));
    CHECK(Undo.Undo(Fixture.Engine).EntitiesRemoved == 1u);
    CHECK_FALSE(LiveWorld.FindEntityByName("ByChat").IsValid());
    CHECK(LiveWorld.FindEntityByName("ByPerson").IsValid());
    CHECK(LiveWorld.FindEntityByName("ByOther").IsValid());

    CHECK_FALSE(Other.InvokeMethod("no_such_command", plana::core::Json::MakeObject()));
    const plana::core::Json Counts = Commands.Inspect();
    CHECK(Counts["commands_run"] == 3);
    CHECK(Counts["commands_failed"] == 0);
}

TEST_CASE("log_read returns new warnings and errors after a sequence", "[agent][log]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_log_read");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        PLANA_LOG_WARN("log read marker {}", 42);
        REQUIRE(
            plana::test::InvokeTool(Dispatcher, "log_read", {{"contains", "log read marker"}}, Result, ErrorCode, Error)
        );
        REQUIRE(Result["lines"].Size() == 1u);
        CHECK(Result["lines"][0]["level"] == "WARN");
        CHECK(Result["lines"][0]["category"] == "Test");
        CHECK(Result["lines"][0]["message"] == "log read marker 42");
        CHECK_FALSE(Result["lines"][0].Contains("system"));  // logged outside any scheduled system
        CHECK(Result["lines"][0]["source"].AsString()->starts_with("TestAgentIpcAndMcp.cpp:"));
        REQUIRE(Result["last_sequence"].IsNumber());
        const std::uint64_t Last = Result["last_sequence"].AsU64().value_or(0);

        PLANA_LOG_INFO("log read info marker");
        REQUIRE(plana::test::InvokeTool(Dispatcher, "log_read", {{"after_sequence", Last}}, Result, ErrorCode, Error));
        for (const plana::core::Json& Line : Result["lines"].Elements()) {
            CHECK(Line["message"] != "log read info marker");
        }
        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "log_read",
                {{"after_sequence", Last}, {"min_level", "info"}, {"contains", "log read info marker"}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["lines"].Size() == 1u);

        CHECK_FALSE(plana::test::InvokeTool(Dispatcher, "log_read", {{"min_level", "loud"}}, Result, ErrorCode, Error));
        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "log_read", {{"category", "Rendering"}}, Result, ErrorCode, Error)
        );
    }
}

TEST_CASE("log_set_level changes one category's lowest kept level", "[agent][log]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_log_set_level");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        const plana::test::ScopedLogLevels LogLevels;

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "log_set_level",
                {{"category", "Physics"}, {"level", "debug"}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["min_levels"]["Physics"] == "debug");
        PLANA_LOG_IN_CATEGORY(Debug, Physics, "set level physics marker");
        PLANA_LOG_IN_CATEGORY(Debug, Render, "set level render marker");

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "log_read",
                {{"min_level", "debug"}, {"contains", "set level"}, {"category", "Physics"}},
                Result,
                ErrorCode,
                Error
            )
        );
        REQUIRE(Result["lines"].Size() == 1u);
        CHECK(Result["lines"][0]["message"] == "set level physics marker");
        CHECK(Result["lines"][0]["category"] == "Physics");
        CHECK(Result["min_levels"]["Physics"] == "debug");
        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "log_read",
                {{"min_level", "debug"}, {"contains", "set level render marker"}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["lines"].IsEmpty());  // Render stayed at its level, so the line was never made

        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "log_set_level", {{"level", "loud"}}, Result, ErrorCode, Error)
        );
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "log_set_level",
                {{"category", "Physic"}, {"level", "info"}},
                Result,
                ErrorCode,
                Error
            )
        );
    }
}

TEST_CASE("world_send_request sends a reflected request by type name", "[agent][world]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_send_request");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId Mover = LiveWorld.FindEntityByName("Mover");
        const std::string MoverUuid = LiveWorld.GetUuid(Mover).ToString();
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_send_request",
                {{"type", "ParticleBurstRequest"}, {"fields", {{"effect", MoverUuid}}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["sent"] == true);
        const std::vector<plana::world::ParticleBurstRequest> Sent =
            LiveWorld.TakeRequests<plana::world::ParticleBurstRequest>();
        REQUIRE(Sent.size() == 1);
        CHECK(LiveWorld.Resolve(Sent[0].Effect) == Mover);

        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "world_send_request", {{"type", "Jump"}}, Result, ErrorCode, Error)
        );
        CHECK(Error.find("AnimationActionRequest") != std::string::npos);
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_send_request",
                {{"type", "ParticleBurstRequest"}, {"fields", {{"entity", MoverUuid}}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(LiveWorld.TakeRequests<plana::world::ParticleBurstRequest>().empty());

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_query",
                {{"schemas", {"AnimationActionRequest"}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["schemas"].Contains("AnimationActionRequest"));
    }
}

TEST_CASE("world_read_messages reads the messages systems wrote in the last tick", "[agent][world]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_messages");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId Mover = LiveWorld.FindEntityByName("Mover");
        const std::string MoverUuid = LiveWorld.GetUuid(Mover).ToString();
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        REQUIRE(Fixture.Engine.StepFrame());
        LiveWorld.WriteMessage(
            plana::physics::CollisionMessage{.EntityA = LiveWorld.MakeRef(Mover), .RelativeSpeedMps = 3.0f}
        );
        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_read_messages",
                {{"type", "CollisionMessage"}},
                Result,
                ErrorCode,
                Error
            )
        );
        bool ReadBack = false;
        for (const plana::core::Json& Message : Result["messages"].Elements()) {
            ReadBack =
                ReadBack || (Message["entity_a"]["uuid"] == MoverUuid && Message["relative_speed_mps"].AsF32() == 3.0f);
        }
        CHECK(ReadBack);

        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "world_read_messages", {{"type", "Hit"}}, Result, ErrorCode, Error)
        );
        CHECK(Error.find("AnimationNotifyMessage") != std::string::npos);

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_query",
                {{"schemas", {"CollisionMessage"}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["schemas"].Contains("CollisionMessage"));
    }
}

TEST_CASE("agent tools send only what was asked for", "[agent][world]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_short_answers");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        const auto Query = [&](const plana::core::Json& Params) {
            return plana::test::InvokeTool(Dispatcher, "world_query", Params, Result, ErrorCode, Error);
        };

        // Editing tools name the components a person or agent may set; world_query schemas describes their fields.
        for (const std::string_view Tool : {"entity_spawn", "entity_patch"}) {
            const plana::core::Json& Components =
                Commands.FindCommand(Tool)->InputSchema["properties"]["components"]["properties"];
            CHECK(Components["PointLight"] == plana::core::Json{{"type", "object"}});
            CHECK_FALSE(Components.Contains("GlobalTransform"));
        }

        REQUIRE(Query({{"name", "Mover"}, {"components", {"Transform"}}}));
        REQUIRE(Result["entities"].Size() == 1u);
        CHECK(Result["entities"][0]["components"].Size() == 1u);
        CHECK(Result["entities"][0]["components"]["Transform"].Contains("position"));
        CHECK_FALSE(Result.Contains("schemas"));
        CHECK_FALSE(Query({{"components", {"Transfrom"}}}));
        CHECK(Error.find("Transfrom") != std::string::npos);
        CHECK_FALSE(Query({{"schemas", {"NoSuchType"}}}));
        CHECK(Error.find("NoSuchType") != std::string::npos);

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "engine_state",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["rewind"].Contains("length_sec"));
        CHECK_FALSE(Result.Contains("systems"));
    }
}

TEST_CASE("sim_set_speed slows the simulation and is refused out of range", "[agent][simulation]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_play_speed");
        REQUIRE(Fixture.Start());
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId Mover = LiveWorld.FindEntityByName("Mover");
        const auto MoverX = [&LiveWorld, Mover] {
            return LiveWorld.Get<plana::world::TransformComponent>(Mover).Position.X;
        };
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_set_speed", {{"speed", 0.5}}, Result, ErrorCode, Error));
        CHECK(Result["speed"] == 0.5);
        CHECK(Result["previous_speed"] == 1.0);
        CHECK(Fixture.Engine.GetPlaySpeed() == 0.5);
        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_step", {{"frames", 60}}, Result, ErrorCode, Error));
        CHECK(MoverX() == Catch::Approx(0.5).margin(1.0e-6));

        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_set_speed", {{"speed", 2.0}}, Result, ErrorCode, Error));
        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_step", {{"frames", 60}}, Result, ErrorCode, Error));
        CHECK(MoverX() == Catch::Approx(1.5).margin(1.0e-6));
        CHECK(Fixture.Engine.Inspect()["play_speed"] == 2.0);

        CHECK_FALSE(plana::test::InvokeTool(Dispatcher, "sim_set_speed", {{"speed", 10.0}}, Result, ErrorCode, Error));
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "sim_set_speed",
                plana::core::Json::MakeObject(),
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Fixture.Engine.GetPlaySpeed() == 2.0);
        Fixture.Engine.SetPlaySpeed(1.0);
    }
}

TEST_CASE("AgentIpcClient refuses requests before it is connected", "[agent][ipc]") {
    plana::agent::AgentIpcClient Client;
    const plana::core::Result<std::string> Raw = Client.SendRawRequest(R"({"jsonrpc":"2.0","id":1,"method":"x"})");
    REQUIRE_FALSE(Raw);
    CHECK(Raw.error().Code == plana::core::ErrorCode::Refused);
    const plana::core::Result<plana::core::Json> Called = Client.Call("world_query", plana::core::Json::MakeObject());
    REQUIRE_FALSE(Called);
    CHECK(Called.error().Message == "AgentIpcClient is not connected");
}
