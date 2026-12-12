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
#include "TestTemporaryPath.h"
#include "plana/agent/AgentAuth.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcClient.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/cli/CliApp.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

// Calls Method on a connected client; REQUIREs a response.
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

// A weightless dynamic body that drifts at a constant velocity: something the simulation moves, which scene saves leave
// out. Its Collider comes from DriftCollider().
[[nodiscard]] plana::core::Json DriftBody(const plana::core::Json& LinearVelocityMps) {
    return {{"gravity_factor", 0.0}, {"initial_linear_velocity_mps", LinearVelocityMps}, {"linear_damping", 0.0}};
}

[[nodiscard]] plana::core::Json DriftCollider() {
    return {{"shape", "Sphere"}, {"radius", 0.25}};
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

    plana::agent::AgentIpcServer ServerA(RuntimeA);
    plana::agent::AgentIpcServer ServerB(RuntimeB);
    // Token files go to a test-local directory; the clients find them there by port, as `--connect-port` does.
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

    // Verify complete state isolation across the two simultaneous instances.
    ResponseA = RequireCall(ClientA, "world_query", plana::core::Json::MakeObject());
    REQUIRE(ResponseA["result"]["total_alive"] == 1);
    REQUIRE(ResponseA["result"]["entities"][0]["name"] == "AlphaOnlyCar");

    ResponseB = RequireCall(ClientB, "world_query", plana::core::Json::MakeObject());
    REQUIRE(ResponseB["result"]["total_alive"] == 2);

    // Also test McpServerBridge remote-attach forwarding over AgentIpcClient!
    plana::agent::McpServerBridge AttachedMcp(ClientA, plana::agent::McpReconnect::Never);
    const plana::core::Json InspectCall = CallMcpTool(AttachedMcp, 10, "subsystem_inspect", {{"subsystem", "all"}});
    REQUIRE_FALSE(InspectCall["isError"].AsBool().value_or(true));
    REQUIRE(InspectCall["structuredContent"]["instance_name"] == "instance-alpha");

    // An AI attached to a running instance can quit it through MCP (the user asked for this on 2026-12-03).
    const plana::core::Json QuitCall = CallMcpTool(AttachedMcp, 11, "engine_quit", plana::core::Json::MakeObject());
    REQUIRE_FALSE(QuitCall["isError"].AsBool().value_or(true));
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

TEST_CASE("MCP stdio stream framing (NDJSON & Content-Length) and tools/list schema", "[agent][mcp]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::agent::AgentDispatcher Dispatcher(EngineRuntime);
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
    // The handshake teaches agents the single axis convention (-Z forward for every entity, cameras included).
    REQUIRE(InitializeResponse["result"]["instructions"].IsString());
    CHECK(InitializeResponse["result"]["instructions"].AsString()->find("local -Z axis") != std::string::npos);
    CHECK(InitializeResponse["result"]["instructions"].AsString()->find("Exposure.ev100") != std::string::npos);

    const auto ToolsResponse = plana::test::ParseJsonText(Line2);
    REQUIRE(ToolsResponse["id"] == 2);
    REQUIRE(ToolsResponse["result"]["tools"].Size() >= 10);
    // Quit and scene restart are listed like every other tool.
    bool ListsQuit = false;
    bool ListsReload = false;
    for (const auto& Tool : ToolsResponse["result"]["tools"].Elements()) {
        ListsQuit = ListsQuit || Tool["name"] == "engine_quit";
        ListsReload = ListsReload || Tool["name"] == "scene_reload";
    }
    CHECK(ListsQuit);
    CHECK(ListsReload);
    REQUIRE(Dispatcher.IsQuitRequested());

    // Malformed parameter types must return clean JSON-RPC InvalidParams (-32602), never throw
    const plana::core::Json BadParamResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 99},
        {"method", "sim_step"},
        {"params", {{"frames", "not_a_number"}}},
    });
    REQUIRE(BadParamResponse.Contains("error"));

    // Multi-header Content-Type + Content-Length framing must parse cleanly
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
    plana::agent::AgentDispatcher Dispatcher2(EngineRuntime);
    plana::agent::McpServerBridge Bridge2(Dispatcher2);
    REQUIRE(Bridge2.RunStreamLoop(HdrInput, HdrOutput) == 0);
    REQUIRE(HdrOutput.str().find("Content-Length:") != std::string::npos);

    EngineRuntime.Shutdown();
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

    plana::agent::AgentDispatcher Dispatcher(EngineRuntime);
    plana::agent::McpServerBridge Bridge(Dispatcher);
    const std::string PingBody = R"({"jsonrpc":"2.0","id":4,"method":"ping"})";
    std::istringstream Input("CONTENT-TYPE: x\r\nContent-Length: 10abc\r\n\r\n" + PingBody);
    std::ostringstream Output;
    (void)Bridge.RunStreamLoop(Input, Output);
    CHECK(Output.str().find(R"("id":4)") == std::string::npos);

    // JSON-RPC text requests: parse errors, empty batches and batches answer on one line.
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

TEST_CASE(
    "AI Agent populates empty scene, moves camera, steps, and captures "
    "verified PNG via MCP",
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
    // Agent captures may only be written inside VFS mounts; this test's 'captures' mount is a temp folder.
    const std::filesystem::path CaptureDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_captures");
    Config.CaptureDirectory = CaptureDirectory.string();

    if (!EngineRuntime.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping GPU E2E visual test");
    }
    EngineRuntime.ClearWorldScene("agent_e2e_empty");
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 0);

    plana::agent::AgentDispatcher Dispatcher(EngineRuntime);
    plana::agent::McpServerBridge Mcp(Dispatcher);

    // 1. Handshake & hermetic baseline tuning via MCP (isolates test from developer live-tuning
    // edits; anti-aliasing off like every golden)
    const auto InitializeResponse = Mcp.HandleMessage({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"protocolVersion", "2024-11-05"}}},
    });
    REQUIRE(InitializeResponse.Contains("result"));

    REQUIRE_FALSE(CallMcpTool(
                      Mcp,
                      100,
                      "tuning_patch",
                      {
                          {"domain", "animation"},
                          {"patch", {{"lod_half_rate_distance_m", 28.0}}},
                      }
    )["isError"]
                      .AsBool()
                      .value_or(true));
    REQUIRE_FALSE(CallMcpTool(
                      Mcp,
                      101,
                      "tuning_patch",
                      {
                          {"domain", "render"},
                          {"patch", {{"draw_world_origin_axes", false}, {"anti_aliasing", "None"}}},
                      }
    )["isError"]
                      .AsBool()
                      .value_or(true));

    // 2. Spawn directional sun light, checker ground plane, spinning box, sphere, and initial
    // camera purely via MCP tool calls on an empty scene! The sun shines along its entity's forward.
    const plana::core::Quat SunRotation = plana::core::RotationFacing(-plana::core::Vec3{0.52f, 0.80f, 0.42f});
    REQUIRE_FALSE(
        CallMcpTool(
            Mcp,
            2,
            "entity_spawn",
            {
                {"name", "Sun"},
                {"components",
                 {
                     // 27800 lux at the default camera EV100 14.5 keeps the golden's pre-exposed sun at 1.0.
                     {"Transform", {{"rotation", {SunRotation.w, SunRotation.x, SunRotation.y, SunRotation.z}}}},
                     {"DirectionalLight", {{"color", {1.0, 0.98, 0.92}}, {"illuminance_lux", 27800.0}}},
                 }},
            }
        )["isError"]
            .AsBool()
            .value_or(true)
    );

    REQUIRE_FALSE(CallMcpTool(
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
    )["isError"]
                      .AsBool()
                      .value_or(true));

    REQUIRE_FALSE(
        CallMcpTool(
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
                      {{"angular_damping", 0.0},
                       {"gravity_factor", 0.0},
                       {"initial_angular_velocity_rad_per_sec", {0.0, 1.2, 0.0}}}},
                     {"Collider", DriftCollider()},
                 }},
            }
        )["isError"]
            .AsBool()
            .value_or(true)
    );

    REQUIRE_FALSE(CallMcpTool(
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
    )["isError"]
                      .AsBool()
                      .value_or(true));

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
    REQUIRE_FALSE(SpawnCamera["isError"].AsBool().value_or(true));
    const std::string CameraUuid = *SpawnCamera["structuredContent"]["uuid"].AsString();

    // 3. Step deterministic fixed-timestep simulation 10 frames via MCP.
    const auto StepResult = CallMcpTool(Mcp, 7, "sim_step", {{"frames", 10}});
    REQUIRE_FALSE(StepResult["isError"].AsBool().value_or(true));
    REQUIRE(StepResult["structuredContent"]["frames_executed"] == 10);
    REQUIRE(StepResult["structuredContent"]["sim_ticks"] == 10);

    // Capture initial viewpoint PNG before moving camera.
    const std::filesystem::path BeforeCameraPng = CaptureDirectory / "before_cam_move.png";
    const auto CapBefore = CallMcpTool(Mcp, 8, "render_capture", {{"output_path", "captures/before_cam_move.png"}});
    REQUIRE_FALSE(CapBefore["isError"].AsBool().value_or(true));
    REQUIRE(std::filesystem::exists(BeforeCameraPng));

    // Physical and escaping output paths are rejected before anything is written.
    const std::filesystem::path OutsidePng = plana::test::MakeUniqueTemporaryPath("plana_outside_capture", ".png");
    for (const std::string& BadPath : {OutsidePng.generic_string(), std::string("captures/../../escape.png")}) {
        const auto Rejected = CallMcpTool(Mcp, 80, "render_capture", {{"output_path", BadPath}});
        INFO("output_path " << BadPath);
        REQUIRE(Rejected["isError"].AsBool().value_or(false));
    }
    REQUIRE_FALSE(std::filesystem::exists(OutsidePng));
    REQUIRE(CapBefore["structuredContent"]["non_background_pixels"].AsU64().value_or(0) > 5000);

    // 4. Move camera via MCP entity_patch + add persistent debug world axes, then capture & verify!
    REQUIRE_FALSE(CallMcpTool(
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
    )["isError"]
                      .AsBool()
                      .value_or(true));

    REQUIRE_FALSE(CallMcpTool(
                      Mcp,
                      10,
                      "debug_draw",
                      {
                          {"kind", "axes"},
                          {"origin", {0.0, 0.05, 0.0}},
                          {"length", 1.8},
                          {"duration_frames", 0},
                      }
    )["isError"]
                      .AsBool()
                      .value_or(true));

    const std::filesystem::path MovedCameraPng = CaptureDirectory / "after_cam_move.png";

    const auto CapAfterFirst = CallMcpTool(
        Mcp,
        11,
        "render_capture",
        {{"output_path", "captures/after_cam_move.png"}, {"include_base64", true}}
    );
    REQUIRE_FALSE(CapAfterFirst["isError"].AsBool().value_or(true));
    REQUIRE(CapAfterFirst["structuredContent"]["png_base64"].AsString()->size() > 256);

    // Verify camera move changed the rendered image significantly.
    plana::render::ImageRgba8 ImageBefore{};
    plana::render::ImageRgba8 ImageAfter{};
    REQUIRE(plana::render::LoadPng(BeforeCameraPng, ImageBefore));
    REQUIRE(plana::render::LoadPng(MovedCameraPng, ImageAfter));
    const auto ViewpointDiff = plana::render::CompareGoldenImage(ImageBefore, ImageAfter);
    REQUIRE_FALSE(ViewpointDiff.Passed);

    const bool SoftwareRasterizer = EngineRuntime.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer;
    plana::test::CheckGoldenImage("agent_scene_320x240.png", ImageAfter, SoftwareRasterizer);

    // The same golden check through the MCP render_capture tool (golden_path), the way an agent verifies a frame.
    const plana::render::GoldenDiffThresholds Thresholds = plana::test::GetGoldenThresholds(SoftwareRasterizer);
    const auto GoldenVerify = CallMcpTool(
        Mcp,
        12,
        "render_capture",
        {
            {"golden_path", "golden/agent_scene_320x240.png"},
            {"max_rmse", Thresholds.MaxRmse},
            {"min_ssim", Thresholds.MinSsim},
        }
    );
    INFO("MCP Golden Result: " << plana::core::ToCompactJsonText(GoldenVerify));
    REQUIRE_FALSE(GoldenVerify["isError"].AsBool().value_or(true));
    REQUIRE(GoldenVerify["structuredContent"]["golden_diff"]["passed"] == true);

    // 5. Verify world_query & perf_inspect (CPU stages + GPU timestamps + 0 Validation errors)
    const auto QueryResult =
        CallMcpTool(Mcp, 13, "world_query", {{"with_components", {"Transform", "Mesh"}}, {"include_schemas", true}});
    REQUIRE(QueryResult["structuredContent"]["matched_count"] == 3);
    REQUIRE(QueryResult["structuredContent"]["component_schemas"].Contains("Mesh"));

    const auto PerformanceResult = CallMcpTool(Mcp, 14, "perf_inspect", plana::core::Json::MakeObject());
    REQUIRE_FALSE(PerformanceResult["isError"].AsBool().value_or(true));
    const auto& Performance = PerformanceResult["structuredContent"];
    REQUIRE(Performance["cpu_stages_ms"].Contains("RenderSync"));
    REQUIRE(Performance["gpu"]["graphics_active"] == true);
    REQUIRE(Performance["gpu"]["draw_calls"].AsU32().value_or(0) >= 4);
    REQUIRE(Performance["gpu"]["debug_lines_submitted"].AsU32().value_or(0) == 3);
    REQUIRE(Performance["validation"]["error_count"] == 0);
    REQUIRE(Performance["validation"]["warning_count"] == 0);

    const auto ValidationStats = EngineRuntime.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(ValidationStats.ErrorCount == 0);
    REQUIRE(ValidationStats.WarningCount == 0);

    EngineRuntime.Shutdown();

    // 6. Verify CLI --rpc batch execution end-to-end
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

    std::error_code Ec;
    std::filesystem::remove_all(CaptureDirectory, Ec);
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

    plana::agent::AgentDispatcher Dispatcher(EngineRuntime);

    // 1. Verify the MCP tool catalog: every tool names a dispatcher method (one snake_case name, no '.'), no
    // duplicates, and it includes tuning_inspect & asset. No fixed tool count, so adding a tool needs no edit here.
    const auto Tools = Dispatcher.BuildToolCatalog();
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
            // Empty params: the call may be refused for missing arguments, but never as an unknown method.
            (void)plana::test::InvokeTool(
                Dispatcher,
                Specification.Name,
                plana::core::Json::MakeObject(),
                ProbeResult,
                ProbeCode,
                ProbeError
            );
            CHECK(ProbeCode != -32601);
        }
    }
    {
        // The old dotted spelling is not a second name: it is refused and the error points at the '_' name.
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
        CHECK(DottedError.find("'_'") != std::string::npos);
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
    bool FoundTuningGet = false;
    bool FoundAssetInspectEnum = false;
    for (const auto& Specification : Tools) {
        if (Specification.Name == "tuning_inspect") {
            FoundTuningGet = true;
        }
        if (Specification.Name == "subsystem_inspect") {
            for (const auto& Item : Specification.InputSchema["properties"]["subsystem"]["enum"].Elements()) {
                if (Item == "asset") {
                    FoundAssetInspectEnum = true;
                }
            }
        }
    }
    REQUIRE(FoundTuningGet);
    REQUIRE(FoundAssetInspectEnum);

    // 2. Spawn valid entity, then verify failed entity_patch & entity_spawn leave it untouched!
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

    // Invalid second component in entity_patch must NOT apply set_name or first component!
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

    // Invalid look_at on existing UUID in entity_spawn must NOT overwrite Name or Transform!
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
    // world_query's "tag" filter matches the Tag component.
    for (const auto& [Tag, Expected] : {std::pair{"OriginalTag", 1u}, std::pair{"OtherTag", 0u}}) {
        const auto ByTag = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 5},
            {"method", "world_query"},
            {"params", {{"tag", Tag}, {"include_components", false}}},
        });
        REQUIRE(ByTag["result"]["entities"].Size() == Expected);
        if (Expected == 1u) {
            CHECK(ByTag["result"]["entities"][0]["tag"] == "OriginalTag");
        }
    }
    REQUIRE(EntityJson["components"]["Transform"]["position"][0].AsF64().value_or(0.0) == Catch::Approx(1.0));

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
    plana::agent::AgentIpcServer Server(Engine);
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    const plana::u16 Port = Server.GetBoundPort();
    std::thread OwnerPump([&]() {
        Server.ServeUntilShutdown();
    });

    // 1. The token file holds this run's random token.
    const std::string& Token = Server.GetAuthToken();
    REQUIRE(Token.size() == 64u);
    REQUIRE(Server.GetTokenFilePath() == plana::agent::GetAgentTokenFilePath(TokenDirectory, Port).string());
    REQUIRE(plana::agent::ReadAgentTokenFile(Server.GetTokenFilePath()) == Token);
    REQUIRE(plana::agent::AgentTokensEqual(Token, Token));
    REQUIRE_FALSE(plana::agent::AgentTokensEqual(Token, std::string(64, '0')));
    REQUIRE_FALSE(plana::agent::AgentTokensEqual(Token, ""));

    const std::string SpawnEvil = R"({"jsonrpc":"2.0","id":7,"method":"entity_spawn","params":{"name":"EvilBox"}})";

    // 2. A wrong token is rejected.
    {
        plana::agent::AgentIpcClient Wrong;
        Wrong.SetAuthToken(std::string(64, 'f'));
        REQUIRE_FALSE(Wrong.Connect(Port));
        REQUIRE(Wrong.GetLastError().find("rejected") != std::string::npos);
    }

    // 3. An RPC sent before agent.auth is answered with an auth error and the connection is closed.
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

    // 4. A browser-style POST whose body is a valid JSON-RPC line never runs: the connection drops at the request
    //    line (also when it arrives after leading blank lines).
    for (const std::string_view Prefix : {std::string_view{}, std::string_view{"\r\n"}}) {
        plana::agent::AgentIpcClient Browser;
        REQUIRE(Browser.ConnectUnauthenticated(Port));
        const std::string HttpRequest = std::string(Prefix) +
            "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://example.invalid\r\nContent-Type: "
            "text/plain\r\n\r\n" +
            SpawnEvil;
        REQUIRE_FALSE(Browser.SendRawRequest(HttpRequest));
    }
    REQUIRE(plana::agent::LooksLikeHttpRequest("GET / HTTP/1.1\r\n"));
    REQUIRE(plana::agent::LooksLikeHttpRequest("\r\nOPTIONS * HTTP/1.1\r\n"));
    REQUIRE_FALSE(plana::agent::LooksLikeHttpRequest(R"({"jsonrpc":"2.0"})"));

    // 5. The legitimate client finds the token file by port, and nothing from the rejected connections ran.
    plana::agent::AgentIpcClient Client;
    Client.SetTokenDirectory(TokenDirectory.string());
    REQUIRE(Client.Connect(Port));
    plana::core::Json Response;
    Response = RequireCall(Client, "world_query", {{"name", "EvilBox"}});
    REQUIRE(Response["result"]["total_alive"] == 0);

    const plana::core::Json ServerInspect = Server.Inspect();
    REQUIRE(ServerInspect["auth_required"] == true);
    REQUIRE(ServerInspect["rejected_connections"].AsU64().value_or(0) >= 4u);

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

    plana::agent::AgentDispatcher Dispatcher(Engine);
    const auto Call = [&](const char* Method, const std::string& Path) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", {{"path", Path}}},
        });
    };

    // A logical path inside the writable content mount works for save and load.
    const plana::core::Json Saved = Call("scene_save", "engine://scenes/agent_ok.scene.json");
    INFO(plana::core::ToCompactJsonText(Saved));
    REQUIRE(Saved.Contains("result"));
    REQUIRE(std::filesystem::exists(TemporaryContent / "scenes" / "agent_ok.scene.json"));
    REQUIRE(Call("scene_load", "engine://scenes/agent_ok.scene.json").Contains("result"));

    // Absolute, drive, UNC, '..' and CWD-relative physical paths are rejected for writes...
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

    // ...and for reads, even when the physical file exists.
    std::filesystem::copy_file(TemporaryContent / "scenes" / "agent_ok.scene.json", OutsideScene, Ec);
    REQUIRE(std::filesystem::exists(OutsideScene));
    const plana::core::Json LoadOutside = Call("scene_load", OutsideScene.generic_string());
    INFO(plana::core::ToCompactJsonText(LoadOutside));
    REQUIRE(LoadOutside.Contains("error"));

    // The VFS keeps accepting physical paths from trusted callers (CLI arguments, tests).
    REQUIRE(Engine.LoadScene(OutsideScene.generic_string()));
    REQUIRE(Engine.GetVfs().ResolveMountedWritePath(OutsideScene.generic_string()).empty());
    REQUIRE_FALSE(Engine.GetVfs().ResolveMountedWritePath("captures/shot.png").empty());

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

    // "Mover" drifts +X as a weightless body; "Post" stands still; "Crate" will lose a component.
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

    plana::agent::AgentDispatcher Dispatcher(Engine);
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

    // A spawned entity that also drifts, an authored move of "Post", a component removal on "Crate".
    (void)Invoke(
        "entity_spawn",
        {{"name", "Lamp"},
         {"uuid", "018f3a10-0000-4000-8000-000000000004"},
         {"components",
          {{"Transform", {{"position", {3.0, 0.0, 0.0}}}},
           {"RigidBody", DriftBody({0.0, 2.0, 0.0})},
           {"Collider", DriftCollider()}}}}
    );
    (void)Invoke("entity_patch", {{"name", "Post"}, {"components", {{"Transform", {{"position", {2.0, 0.0, 5.0}}}}}}});
    (void)Invoke("entity_patch", {{"name", "Crate"}, {"remove_components", {"Tag"}}});
    (void)Invoke("sim_step", {{"frames", 30}});

    // The simulation really moved Mover and Lamp...
    plana::world::World& LiveWorld = Engine.GetWorld();
    const auto* MoverTransform =
        LiveWorld.TryGet<plana::world::TransformComponent>(LiveWorld.FindEntityByName("Mover"));
    REQUIRE(MoverTransform != nullptr);
    REQUIRE(MoverTransform->Position.X > 0.1);

    // ...but the save keeps their authored positions and only the requested changes.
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
    CHECK((*Mover)["components"]["Transform"]["position"] == plana::core::Json{0.0, 0.0, 0.0});
    CHECK((*Post)["components"]["Transform"]["position"] == plana::core::Json{2.0, 0.0, 5.0});
    CHECK_FALSE((*Crate)["components"].Contains("Tag"));
    CHECK((*Lamp)["components"]["Transform"]["position"] == plana::core::Json{3.0, 0.0, 0.0});

    // Destroying a saved entity removes it on the next save; a copy elsewhere keeps the change set.
    (void)Invoke("entity_despawn", {{"name", "Lamp"}});
    (void)Invoke("scene_save", {{"path", "engine://scenes/edits_copy.scene.json"}});
    CHECK_FALSE(Engine.GetSceneEdits().IsEmpty());
    CHECK(FindSaved(ReadSaved("edits_copy.scene.json"), "Lamp") == nullptr);
    CHECK(FindSaved(ReadSaved("edits.scene.json"), "Lamp") != nullptr);

    // An entity created outside the change set (e.g. by a game system) is never saved by accident.
    const plana::world::EntityId Unrecorded = LiveWorld.Spawn("SpawnedByGame");
    (void)LiveWorld.AddOrReplace<plana::world::TransformComponent>(Unrecorded);
    (void)Invoke(
        "entity_patch",
        {{"name", "SpawnedByGame"}, {"components", {{"Transform", {{"position", {1.0, 1.0, 1.0}}}}}}}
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

    plana::agent::AgentDispatcher Dispatcher(Engine);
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
    // A child's Transform is relative to its parent; its world pose (GlobalTransform) follows the parent.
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

    // look_at aims in world space, so it is refused on a child; a root-only component refuses the parent.
    CHECK_FALSE(Invoke("entity_patch", {{"uuid", ChildUuid}, {"look_at", {0.0, 0.0, 10.0}}}, Error));
    CHECK_FALSE(Invoke(
        "entity_patch",
        {{"uuid", ChildUuid}, {"components", {{"RigidBody", plana::core::Json::MakeObject()}}}},
        Error
    ));
    CHECK(Error.find("RigidBody") != std::string::npos);

    // A parent nobody has, the entity itself, or a cycle are refused.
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

    // Unparenting (zero Uuid) and then moving in world space is fine.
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

TEST_CASE("Agent entity targets are a uuid or a unique name, never an EntityId", "[agent][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("targets");

    plana::agent::AgentDispatcher Dispatcher(Engine);
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& OutError) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        OutError.clear();
        return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, OutError);
    };
    constexpr const char* FirstUuid = "018f3a10-0000-4000-8000-0000000000b1";
    constexpr const char* SecondUuid = "018f3a10-0000-4000-8000-0000000000b2";
    std::string Error;

    REQUIRE(Invoke("entity_spawn", {{"name", "Crate"}, {"uuid", FirstUuid}}, Error));
    REQUIRE(Invoke("entity_spawn", {{"name", "Unique"}}, Error));

    // A unique name works; an EntityId never does (it is not stable across runs).
    CHECK(Invoke("entity_patch", {{"name", "Unique"}, {"set_name", "Found"}}, Error));
    CHECK_FALSE(Invoke("entity_patch", {{"entity_id", 1}, {"set_name", "x"}}, Error));
    CHECK(Error.find("entity_id") != std::string::npos);

    // Two entities with one name: the name no longer picks one, and the error lists both uuids.
    REQUIRE(Invoke("entity_spawn", {{"name", "Crate"}, {"uuid", SecondUuid}}, Error));
    CHECK_FALSE(Invoke("entity_patch", {{"name", "Crate"}, {"set_name", "x"}}, Error));
    CHECK(Error.find(FirstUuid) != std::string::npos);
    CHECK(Error.find(SecondUuid) != std::string::npos);
    CHECK(Invoke("entity_patch", {{"uuid", SecondUuid}, {"set_name", "Second"}}, Error));

    Engine.Shutdown();
}

TEST_CASE("entity_spawn without a uuid gives a random one, not the game's seeded sequence", "[agent]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Two sessions with the same seed: seeded Uuids would repeat, so scenes edited in different sessions would
    // share Uuids and collide once combined (prefabs, streaming cells).
    std::vector<std::string> SpawnedUuids;
    for (plana::i32 Session = 0; Session < 2; ++Session) {
        plana::runtime::Runtime Engine;
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        REQUIRE(Engine.Initialize(Config));
        Engine.ClearWorldScene("random_uuid");

        plana::agent::AgentDispatcher Dispatcher(Engine);
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        REQUIRE(plana::test::InvokeTool(Dispatcher, "entity_spawn", {{"name", "Crate"}}, Result, ErrorCode, Error));
        const std::string Spawned = Result.StringOr("uuid");
        plana::core::Uuid Parsed{};
        REQUIRE(plana::core::Uuid::TryParse(Spawned, Parsed));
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

    plana::agent::AgentDispatcher Dispatcher(Engine);
    const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& OutError) {
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        OutError.clear();
        return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, OutError);
    };
    std::string Error;
    REQUIRE(Invoke("entity_spawn", {{"name", "Crate"}}, Error));

    // A misspelled filter used to be ignored and returned every entity; now it names the key and the allowed ones.
    CHECK_FALSE(Invoke("world_query", {{"with_component", {"Transform"}}}, Error));
    CHECK(Error.find("'with_component'") != std::string::npos);
    CHECK(Error.find("with_components") != std::string::npos);
    CHECK(Invoke("world_query", {{"with_components", {"Transform"}}}, Error));

    // Nested objects, value types and ranges are checked too.
    CHECK_FALSE(Invoke("sim_step", {{"frames", 1}, {"observe", {{"entity", true}}}}, Error));
    CHECK(Error.find("params.observe") != std::string::npos);
    CHECK_FALSE(Invoke("sim_step", {{"frames", "1"}}, Error));
    CHECK(Error.find("params.frames") != std::string::npos);
    CHECK_FALSE(Invoke("sim_set_speed", {{"speed", 9.0}}, Error));
    CHECK_FALSE(Invoke("perf_inspect", {{"anything", 1}}, Error));

    // The MCP catalog shows the same closed objects, so clients see which keys exist.
    for (const plana::agent::AgentToolSpecification& Tool : Dispatcher.BuildToolCatalog()) {
        INFO("tool " << Tool.Name);
        CHECK_FALSE(Tool.InputSchema["additionalProperties"].AsBool().value_or(true));
    }
    // tuning_patch takes fields only inside 'patch'; the domain's reflection refuses unknown ones there.
    CHECK_FALSE(Invoke("tuning_patch", {{"domain", "ragdoll"}, {"total_mass_kg", 80.0}}, Error));
    CHECK_FALSE(Invoke("tuning_patch", {{"domain", "ragdoll"}, {"patch", {{"no_such_field", 1.0}}}}, Error));
    CHECK(Error.find("no_such_field") != std::string::npos);

    Engine.Shutdown();
}

namespace {

// A headless runtime on a temp content root holding scenes/agent.scene.json: "Mover" drifts +X as a weightless body,
// "Post" stands still with only a Transform.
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
        return Engine.Initialize(Config);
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
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        const auto TryInvoke =
            [&Dispatcher](std::string_view Method, const plana::core::Json& Params, std::string& Error) {
                plana::core::Json Result;
                plana::i32 ErrorCode = 0;
                Error.clear();
                return plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
            };
        std::string Error;

        (void)TryInvoke("sim_step", {{"frames", 30}}, Error);

        // spawn never changes an existing entity: that would record its whole simulated state as new.
        CHECK_FALSE(TryInvoke(
            "entity_spawn",
            {{"uuid", "018f3a10-0000-4000-8000-0000000000c1"}, {"components", {{"Tag", {{"tag", "respawned"}}}}}},
            Error
        ));
        CHECK(Error.find("entity_patch") != std::string::npos);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // A spawned entity that drifts, then gets one more field patched after ticks.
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
        (void)TryInvoke("sim_step", {{"frames", 30}}, Error);
        REQUIRE(TryInvoke(
            "entity_patch",
            {{"name", "Lamp"}, {"components", {{"Transform", {{"scale", {2.0, 2.0, 2.0}}}}}}},
            Error
        ));

        // Mover: one changed field of a component the file has; its drifted position stays out.
        REQUIRE(TryInvoke(
            "entity_patch",
            {{"name", "Mover"}, {"components", {{"RigidBody", {{"initial_linear_velocity_mps", {2.0, 0.0, 0.0}}}}}}},
            Error
        ));

        // Post: a component a game system added (file lacks it) moved by the simulation, then one field patched.
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId PostEntity = LiveWorld.FindEntityByName("Post");
        LiveWorld.AddOrReplace<plana::physics::ColliderComponent>(PostEntity);
        auto& GameAdded = LiveWorld.AddOrReplace<plana::physics::RigidBodyComponent>(PostEntity);
        GameAdded.GravityFactor = 0.0f;
        GameAdded.LinearDamping = 0.0f;
        GameAdded.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 4.0f};
        (void)TryInvoke("sim_step", {{"frames", 10}}, Error);
        REQUIRE(
            TryInvoke("entity_patch", {{"name", "Post"}, {"components", {{"RigidBody", {{"enabled", false}}}}}}, Error)
        );

        REQUIRE(TryInvoke("scene_save", {{"path", "engine://scenes/agent.scene.json"}}, Error));
        const plana::core::Json Saved = Fixture.ReadSaved();
        const plana::core::Json* Mover = FindSavedEntity(Saved, "Mover");
        const plana::core::Json* Post = FindSavedEntity(Saved, "Post");
        const plana::core::Json* Lamp = FindSavedEntity(Saved, "Lamp");
        REQUIRE((Mover != nullptr && Post != nullptr && Lamp != nullptr));
        CHECK((*Mover)["components"]["Transform"]["position"] == plana::core::Json{0.0, 0.0, 0.0});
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
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);

        // Every tool states its kind at the end of its description; exactly the spawns and patch are edits.
        std::vector<std::string> EditTools;
        for (const plana::agent::AgentToolSpecification& Specification : Dispatcher.BuildToolCatalog()) {
            const std::string Tag = std::format("[{}:", plana::agent::AgentToolKindToString(Specification.Kind));
            INFO(Specification.Name);
            CHECK(Specification.Description.find(Tag) != std::string::npos);
            if (Specification.Kind == plana::agent::AgentToolKind::Edit) {
                EditTools.emplace_back(Specification.Name);
            }
        }
        CHECK(
            EditTools ==
            std::vector<std::string>{"entity_spawn", "prefab_spawn", "prefab_create", "entity_patch", "entity_despawn"}
        );

        // Query and control tools leave the change set empty.
        const auto Invoke = [&Dispatcher](std::string_view Method, const plana::core::Json& Params) {
            plana::core::Json Result;
            plana::i32 ErrorCode = 0;
            std::string Error;
            INFO(Method << " " << plana::core::ToCompactJsonText(Params) << " -> " << Error);
            REQUIRE(plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error));
            return Result;
        };
        (void)Invoke("world_query", plana::core::Json::MakeObject());
        (void)Invoke("subsystem_inspect", {{"subsystem", "world"}});
        (void)Invoke("perf_inspect", plana::core::Json::MakeObject());
        (void)Invoke("tuning_inspect", plana::core::Json::MakeObject());
        (void)Invoke("tuning_patch", {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 28.0}}}});
        (void)Invoke("debug_draw", {{"kind", "axes"}, {"origin", {0.0, 0.0, 0.0}}, {"length", 1.0}});
        (void)Invoke("sim_step", {{"frames", 5}});
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // scene_clear empties the world and drops unsaved edits along with it.
        (void)Invoke("entity_patch", {{"name", "Post"}, {"components", {{"Tag", {{"tag", "edited"}}}}}});
        CHECK_FALSE(Fixture.Engine.GetSceneEdits().IsEmpty());
        const plana::core::Json Cleared = Invoke("scene_clear", {{"scene_name", "blank"}});
        CHECK(Cleared["cleared"] == true);
        CHECK(Cleared["alive_entities"] == 0u);
        CHECK(Fixture.Engine.GetWorld().GetSceneName() == "blank");
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());
    }
}

TEST_CASE("scene_reload restarts the loaded scene from its file", "[agent][scene]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_scene_reload");
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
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

        // Simulate, spawn and patch, then restart: everything is back to the file's starting state.
        REQUIRE(TryInvoke("sim_step", {{"frames", 30}}, Result));
        REQUIRE(MoverX() > 0.1);
        REQUIRE(TryInvoke("entity_spawn", {{"name", "Extra"}}, Result));
        REQUIRE(TryInvoke("entity_patch", {{"name", "Post"}, {"components", {{"Tag", {{"tag", "edited"}}}}}}, Result));
        // Mover, Post, Extra and the Player of slot 0, which joined when the scene loaded.
        REQUIRE(LiveWorld.GetAliveEntityCount() == 4u);

        REQUIRE(TryInvoke("scene_reload", plana::core::Json::MakeObject(), Result));
        CHECK(Result["reloaded"] == true);
        CHECK(Result["path"] == "engine://scenes/agent.scene.json");
        CHECK(Result["alive_entities"] == 3u);
        CHECK(Result["discarded_edited_entities"] == 2u);
        CHECK(MoverX() == 0.0);
        CHECK_FALSE(LiveWorld.FindEntityByName("Extra").IsValid());
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // The restarted scene simulates again like a fresh load.
        REQUIRE(TryInvoke("sim_step", {{"frames", 30}}, Result));
        CHECK(MoverX() > 0.1);

        // After scene_clear no file is loaded, so there is nothing to restart.
        REQUIRE(TryInvoke("scene_clear", plana::core::Json::MakeObject(), Result));
        CHECK_FALSE(TryInvoke("scene_reload", plana::core::Json::MakeObject(), Result));
    }
}

TEST_CASE("engine_rebuild_restart only works when the DevTools AI chat can carry it out", "[agent][ai_chat]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_rebuild_restart");
        REQUIRE(Fixture.Start());
        // The chat's own dispatcher and an external client's (--agent-port, --rpc) share the process's switch.
        plana::agent::AgentDispatcher ChatDispatcher(Fixture.Engine);
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        const auto Switch = std::make_shared<plana::agent::RebuildRestartSwitch>();
        ChatDispatcher.SetRebuildRestartSwitch(Switch);
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        // Headless or plain runs have no host that rebuilds and relaunches: the command fails and quits nothing.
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
        CHECK(Error.find("DevTools AI chat") != std::string::npos);
        Dispatcher.SetRebuildRestartSwitch(Switch);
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
        CHECK_FALSE(Switch->TakeRequest());

        // The chat marks it available: an external connection's request reaches the chat host.
        Switch->SetAvailable(true);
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
        CHECK(Switch->TakeRequest());
        CHECK_FALSE(Switch->TakeRequest());  // taken once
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
        // The chat closing drops a request it has not taken.
        Switch->SetAvailable(false);
        CHECK_FALSE(Switch->TakeRequest());
        // A CLI run with --agent-port hands its server the process's switch (none without DevTools: refused).
        const std::array<std::string_view, 4> CliArgs = {"--agent-port", "0", "--frames", "1"};
        CHECK(plana::cli::RunCli(CliArgs) == 0);
        CHECK_FALSE(Dispatcher.IsQuitRequested());  // the chat host quits after the AI's reply, not the command

        const std::vector<plana::agent::AgentToolSpecification> Tools =
            plana::agent::AgentDispatcher::BuildDefaultToolCatalog();
        CHECK(std::ranges::any_of(Tools, [](const plana::agent::AgentToolSpecification& Tool) {
            return Tool.Name == "engine_rebuild_restart" && Tool.Kind == plana::agent::AgentToolKind::Control;
        }));
        // Every listed tool carries its handler, and each name is listed once.
        CHECK(std::ranges::all_of(Tools, [](const plana::agent::AgentToolSpecification& Tool) {
            return Tool.Run != nullptr;
        }));
        std::vector<std::string_view> Names(Tools.size());
        std::ranges::transform(Tools, Names.begin(), &plana::agent::AgentToolSpecification::Name);
        std::ranges::sort(Names);
        CHECK(std::ranges::adjacent_find(Names) == Names.end());
    }
}

TEST_CASE("The same agent command sequence reproduces the same world", "[agent][determinism]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const auto Run = [](const char* TemporaryName) {
        AgentSceneFixture Fixture(TemporaryName);
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        // A spawn without a uuid gets a random one (edit-made entity), so a replayed script carries the uuid the
        // first run's entity_spawn answered with.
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
              {{"name", "Mover"},
               {"components", {{"RigidBody", {{"initial_linear_velocity_mps", {0.0, 0.0, -3.0}}}}}}}}},
            {{"method", "sim_step"}, {"params", {{"frames", 25}}}},
            {{"method", "entity_patch"}, {"params", {{"name", "Post"}, {"look_at", {1.0, 2.0, 3.0}}}}},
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
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        plana::agent::AgentUndoJournal Journal;
        Dispatcher.SetUndoJournal(&Journal);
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
        const auto LodDistance = [&LiveWorld]() {
            return LiveWorld.GetTuning<plana::anim::AnimationTuningParams>().LodHalfRateDistanceM;
        };
        const plana::f32 LodDistanceBefore = LodDistance();

        // A turn that patches, renames, spawns and tunes, while the simulation runs.
        Journal.BeginTurn(Fixture.Engine);
        (void)Invoke(
            "entity_patch",
            {{"name", "Post"}, {"components", {{"Transform", {{"position", {1.0, 2.0, 3.0}}}}}}}
        );
        (void)Invoke("entity_patch", {{"name", "Post"}, {"components", {{"Tag", {{"tag", "edited"}}}}}});
        (void)Invoke("entity_spawn", {{"name", "Extra"}});
        (void)Invoke(
            "tuning_patch",
            {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", LodDistanceBefore + 5.0}}}}
        );
        (void)Invoke("sim_step", {{"frames", 30}});
        CHECK(Journal.EndTurn());
        const plana::agent::AgentUndoTurnSummary Summary = Journal.GetLastTurnSummary();
        CHECK(Summary.EntityCount == 2u);
        CHECK(Summary.TuningDomainCount == 1u);
        CHECK_FALSE(Summary.SceneReplaced);
        const double MoverXAfterTurn = PositionOf(Mover).X;
        REQUIRE(MoverXAfterTurn > 0.1);

        const plana::agent::AgentUndoResult Undone = Journal.UndoLastTurn(Fixture.Engine);
        CHECK(Undone.Problems.empty());
        CHECK(Undone.EntitiesRestored == 1u);
        CHECK(Undone.EntitiesRemoved == 1u);
        CHECK(Undone.TuningDomainsRestored == std::vector<std::string>{"animation"});
        CHECK(PositionOf(Post).X == 0.0);
        CHECK(PositionOf(Post).Z == 5.0);
        CHECK_FALSE(LiveWorld.Has<plana::world::TagComponent>(Post));
        CHECK_FALSE(Find("Extra").IsValid());
        CHECK(LodDistance() == LodDistanceBefore);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());
        CHECK(PositionOf(Mover).X == MoverXAfterTurn);  // simulation progress stays
        CHECK(Journal.GetTurnCount() == 0u);

        // Destroying an entity and removing a component come back too.
        Journal.BeginTurn(Fixture.Engine);
        (void)Invoke("entity_despawn", {{"name", "Post"}});
        (void)Invoke("entity_patch", {{"name", "Mover"}, {"remove_components", {"RigidBody"}}});
        CHECK(Journal.EndTurn());
        REQUIRE_FALSE(Find("Post").IsValid());
        REQUIRE(LiveWorld.TryGet<plana::physics::RigidBodyComponent>(Mover) == nullptr);
        CHECK(Journal.UndoLastTurn(Fixture.Engine).Problems.empty());
        const plana::world::EntityId RestoredPost = Find("Post");
        REQUIRE(RestoredPost.IsValid());
        CHECK(LiveWorld.GetUuid(RestoredPost).ToString() == "018f3a10-0000-4000-8000-0000000000c2");
        CHECK(PositionOf(RestoredPost).Z == 5.0);
        const auto* Body = LiveWorld.TryGet<plana::physics::RigidBodyComponent>(Mover);
        REQUIRE(Body != nullptr);
        CHECK(Body->InitialLinearVelocityMps.x == 1.0f);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // Destroying a parent takes its child along, and undo brings both back with the link intact.
        const plana::world::EntityId PostChild = LiveWorld.Spawn("PostLamp");
        (void)LiveWorld.AddOrReplace<plana::world::TransformComponent>(PostChild);
        LiveWorld.AddOrReplace<plana::world::ChildOfComponent>(PostChild).Parent = LiveWorld.MakeRef(RestoredPost);
        const plana::core::Uuid PostChildUuid = LiveWorld.GetUuid(PostChild);
        Journal.BeginTurn(Fixture.Engine);
        const plana::core::Json DespawnResult = Invoke("entity_despawn", {{"name", "Post"}});
        CHECK(Journal.EndTurn());
        CHECK(
            DespawnResult["despawned_uuids"] ==
            plana::core::Json{"018f3a10-0000-4000-8000-0000000000c2", PostChildUuid.ToString()}
        );
        REQUIRE_FALSE(LiveWorld.FindEntityByUuid(PostChildUuid).IsValid());
        CHECK(Journal.UndoLastTurn(Fixture.Engine).Problems.empty());
        const plana::world::EntityId RestoredChild = LiveWorld.FindEntityByUuid(PostChildUuid);
        REQUIRE(RestoredChild.IsValid());
        CHECK(
            LiveWorld.TryGet<plana::world::ChildOfComponent>(RestoredChild)->Parent.Id ==
            LiveWorld.GetUuid(Find("Post"))
        );
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // A turn that only looks changes nothing and is not kept.
        Journal.BeginTurn(Fixture.Engine);
        (void)Invoke("world_query", plana::core::Json::MakeObject());
        CHECK_FALSE(Journal.EndTurn());

        // Edits before a scene reload cannot come back; undo says so.
        Journal.BeginTurn(Fixture.Engine);
        (void)Invoke("entity_patch", {{"name", "Post"}, {"components", {{"Tag", {{"tag", "before reload"}}}}}});
        (void)Invoke("scene_reload", plana::core::Json::MakeObject());
        CHECK(Journal.EndTurn());
        CHECK(Journal.GetLastTurnSummary().SceneReplaced);
        CHECK_FALSE(Journal.UndoLastTurn(Fixture.Engine).Problems.empty());

        Dispatcher.SetUndoJournal(nullptr);
    }
}

TEST_CASE("log_read returns new warnings and errors after a sequence", "[agent][log]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_log_read");
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        PLANA_LOG_WARN(Test, "log read marker {}", 42);
        REQUIRE(
            plana::test::InvokeTool(Dispatcher, "log_read", {{"contains", "log read marker"}}, Result, ErrorCode, Error)
        );
        REQUIRE(Result["lines"].Size() == 1u);
        CHECK(Result["lines"][0]["level"] == "WARN");
        CHECK(Result["lines"][0]["category"] == "Test");
        CHECK(Result["lines"][0]["message"] == "log read marker 42");
        CHECK_FALSE(Result["lines"][0].Contains("system"));  // logged outside any scheduled system
        CHECK(Result["lines"][0]["source"].AsString()->starts_with("TestAgentIpcAndMcp.cpp:"));
        const std::uint64_t Last = Result["last_sequence"].AsU64().value_or(0);

        // Only lines after the cursor; info lines only when asked for.
        PLANA_LOG_INFO(Test, "log read info marker");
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
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;
        const plana::core::LogLevel PreviousPhysics =
            plana::core::Logger::GetMinLevel(plana::core::LogCategory::Physics);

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
        PLANA_LOG_DEBUG(Physics, "set level physics marker");
        PLANA_LOG_DEBUG(Render, "set level render marker");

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
        plana::core::Logger::SetMinLevel(plana::core::LogCategory::Physics, PreviousPhysics);
    }
}

TEST_CASE("world_send_request sends a reflected request by type name", "[agent][world]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_send_request");
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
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
        const std::vector<plana::particles::ParticleBurstRequest> Sent =
            LiveWorld.TakeRequests<plana::particles::ParticleBurstRequest>();
        REQUIRE(Sent.size() == 1);
        CHECK(LiveWorld.Resolve(Sent[0].Effect) == Mover);

        // An unknown type names the registered ones; an unknown field is refused and nothing is queued.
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
        CHECK(LiveWorld.TakeRequests<plana::particles::ParticleBurstRequest>().empty());

        REQUIRE(
            plana::test::InvokeTool(Dispatcher, "world_query", {{"include_schemas", true}}, Result, ErrorCode, Error)
        );
        CHECK(Result["request_schemas"].Contains("AnimationActionRequest"));
    }
}

TEST_CASE("world_write_message reaches the next running tick and world_read_messages reads it back", "[agent][world]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_messages");
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId Mover = LiveWorld.FindEntityByName("Mover");
        const std::string MoverUuid = LiveWorld.GetUuid(Mover).ToString();
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        REQUIRE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_write_message",
                {{"type", "CollisionMessage"}, {"fields", {{"entity_a", MoverUuid}, {"is_trigger_overlap", true}}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Result["written"] == true);

        // A paused tick runs no game systems, so the message keeps waiting for the next running tick.
        const auto SawWrittenMessage = [&LiveWorld, Mover] {
            bool Saw = false;
            for (const plana::physics::CollisionMessage& Contact :
                 LiveWorld.ReadMessages<plana::physics::CollisionMessage>()) {
                Saw = Saw || (Contact.IsTriggerOverlap && LiveWorld.Resolve(Contact.EntityA) == Mover);
            }
            return Saw;
        };
        Fixture.Engine.SetSimulationPaused(true);
        REQUIRE(Fixture.Engine.StepFrame());
        CHECK_FALSE(SawWrittenMessage());
        Fixture.Engine.SetSimulationPaused(false);
        REQUIRE(Fixture.Engine.StepFrame());

        // The tick's readers saw it: it is among the tick's messages, its entity resolving to the Mover.
        CHECK(SawWrittenMessage());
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
            ReadBack = ReadBack || Message["entity_a"] == MoverUuid;
        }
        CHECK(ReadBack);

        // An unknown type names the registered ones; an unknown field is refused.
        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "world_read_messages", {{"type", "Hit"}}, Result, ErrorCode, Error)
        );
        CHECK(Error.find("AnimationNotifyMessage") != std::string::npos);
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "world_write_message",
                {{"type", "CollisionMessage"}, {"fields", {{"entity", MoverUuid}}}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK_FALSE(
            plana::test::InvokeTool(Dispatcher, "world_write_message", {{"type", "Hit"}}, Result, ErrorCode, Error)
        );

        REQUIRE(
            plana::test::InvokeTool(Dispatcher, "world_query", {{"include_schemas", true}}, Result, ErrorCode, Error)
        );
        CHECK(Result["message_schemas"].Contains("CollisionMessage"));
    }
}

TEST_CASE("sim_set_speed slows the simulation and is refused out of range", "[agent][simulation]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        AgentSceneFixture Fixture("plana_agent_play_speed");
        REQUIRE(Fixture.Start());
        plana::agent::AgentDispatcher Dispatcher(Fixture.Engine);
        plana::world::World& LiveWorld = Fixture.Engine.GetWorld();
        const plana::world::EntityId Mover = LiveWorld.FindEntityByName("Mover");
        const auto MoverX = [&LiveWorld, Mover] {
            return LiveWorld.TryGet<plana::world::TransformComponent>(Mover)->Position.X;
        };
        plana::core::Json Result;
        plana::i32 ErrorCode = 0;
        std::string Error;

        // Mover goes 1 m/s; at half speed 60 deterministic frames move it half a meter.
        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_set_speed", {{"speed", 0.5}}, Result, ErrorCode, Error));
        CHECK(Result["speed"] == 0.5);
        CHECK(Result["previous_speed"] == 1.0);
        CHECK(Fixture.Engine.GetPlaySpeed() == 0.5);
        REQUIRE(plana::test::InvokeTool(Dispatcher, "sim_step", {{"frames", 60}}, Result, ErrorCode, Error));
        CHECK(MoverX() == Catch::Approx(0.5).margin(1.0e-6));

        // The deterministic clock keeps one tick per frame under fast forward.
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

    // The MCP bridge over that client answers a tool call with the client's refusal.
    plana::agent::McpServerBridge Bridge(Client, plana::agent::McpReconnect::Never);
    std::istringstream Input(
        R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"world_query","arguments":{}}})"
        "\n"
    );
    std::ostringstream Output;
    (void)Bridge.RunStreamLoop(Input, Output);
    CHECK(Output.str().find("AgentIpcClient is not connected") != std::string::npos);
}

TEST_CASE(
    "An agent started apart finds the newest running engine, skips files crashed engines left and finds it again",
    "[agent][ipc][mcp]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path TokenDirectory = plana::test::MakeUniqueTemporaryPath("plana_agent_running");
    std::filesystem::create_directories(TokenDirectory);

    plana::agent::AgentIpcClient Client;
    Client.SetTokenDirectory(TokenDirectory.string());
    plana::agent::McpServerBridge Bridge(Client, plana::agent::McpReconnect::RunningEngine);
    const plana::core::Json InspectArgs{{"subsystem", "all"}};

    // No engine yet: the bridge still answers, and the call says how to start one.
    const plana::core::Json NoEngine = CallMcpTool(Bridge, 1, "subsystem_inspect", InspectArgs);
    CHECK(NoEngine["isError"].AsBool().value_or(false));
    CHECK(NoEngine["structuredContent"].StringOr("error", "").starts_with("no running PlanaEngine"));

    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    plana::runtime::Runtime OlderRuntime;
    plana::runtime::Runtime NewerRuntime;
    Config.InstanceName = "instance-older";
    REQUIRE(OlderRuntime.Initialize(Config));
    Config.InstanceName = "instance-newer";
    REQUIRE(NewerRuntime.Initialize(Config));
    plana::agent::AgentIpcServer OlderServer(OlderRuntime);
    plana::agent::AgentIpcServer NewerServer(NewerRuntime);
    REQUIRE(OlderServer.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
    REQUIRE(NewerServer.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));

    // A crashed engine leaves its token file, the newest of all, on a port nothing listens on any more.
    plana::u16 CrashedPort = 0;
    {
        plana::agent::AgentIpcServer Crashed(OlderRuntime);
        REQUIRE(Crashed.Start({.Port = 0, .TokenDirectory = TokenDirectory.string()}));
        CrashedPort = Crashed.GetBoundPort();
        Crashed.Stop();
    }
    const std::filesystem::path CrashedFile = plana::agent::GetAgentTokenFilePath(TokenDirectory, CrashedPort);
    REQUIRE(plana::agent::WriteAgentTokenFile(CrashedFile, plana::agent::GenerateAgentAuthToken()));
    const std::filesystem::file_time_type Now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(
        plana::agent::GetAgentTokenFilePath(TokenDirectory, OlderServer.GetBoundPort()),
        Now - std::chrono::minutes(3)
    );
    std::filesystem::last_write_time(
        plana::agent::GetAgentTokenFilePath(TokenDirectory, NewerServer.GetBoundPort()),
        Now - std::chrono::minutes(2)
    );
    std::filesystem::last_write_time(CrashedFile, Now - std::chrono::minutes(1));
    CHECK(
        plana::agent::ListAnnouncedAgentPorts(TokenDirectory) ==
        std::vector<plana::u16>{CrashedPort, NewerServer.GetBoundPort(), OlderServer.GetBoundPort()}
    );

    std::thread OlderPump([&]() {
        OlderServer.ServeUntilShutdown();
    });
    std::thread NewerPump([&]() {
        NewerServer.ServeUntilShutdown();
    });

    const plana::core::Json FoundNewer = CallMcpTool(Bridge, 2, "subsystem_inspect", InspectArgs);
    CHECK(FoundNewer["structuredContent"]["instance_name"] == "instance-newer");
    CHECK_FALSE(std::filesystem::exists(CrashedFile));

    // The newer engine closes (a restart looks the same) and the connection drops with it: the next call finds the
    // engine still running.
    (void)CallMcpTool(Bridge, 3, "engine_quit", plana::core::Json::MakeObject());
    NewerPump.join();
    NewerServer.Stop();
    Client.Disconnect();
    const plana::core::Json FoundOlder = CallMcpTool(Bridge, 5, "subsystem_inspect", InspectArgs);
    CHECK(FoundOlder["structuredContent"]["instance_name"] == "instance-older");

    (void)CallMcpTool(Bridge, 6, "engine_quit", plana::core::Json::MakeObject());
    OlderPump.join();
    Client.Disconnect();
    OlderServer.Stop();
    OlderRuntime.Shutdown();
    NewerRuntime.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(TokenDirectory, Ec);
}
