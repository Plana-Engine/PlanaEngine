#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Menu = R"({
  "schema_version": 5,
  "screen": "menu",
  "input_mode": "menu",
  "entities": [
    {"uuid": "7b000000-0000-4000-8000-000000000001", "name": "resume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "menu.resume"}}}
  ]
})";

struct ResumeCountResource {
    static constexpr std::string_view ResourceName = "ResumeCount";
    u32 Resumed = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ResumeCountResource>("ResumeCount", "Test game resource: menu.resume actions heard.")
                .Field("Resumed", &ResumeCountResource::Resumed)
                .Build();
        return Descriptor;
    }
};

using ResumeWorld = gameplay::GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<ResumeCountResource>>;

void CountResumes(ResumeWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        World.GetResource<ResumeCountResource>().Resumed += Message.Action == "menu.resume"_id ? 1u : 0u;
    }
}

class ResumeGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "agent_ui_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<ResumeCountResource>();
        Components.RegisterUiAction("menu.resume");
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "agent_ui_game.count", .Stage = world::SystemStage::PrePhysics}, CountResumes);
    }
};

core::Json Call(agent::AgentDispatcher& Dispatcher, std::string_view Method, core::Json Params) {
    return Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", std::string(Method)},
        {"params", std::move(Params)},
    });
}

}  // namespace

TEST_CASE("Without graphics the agent's UI queries say there is no UI", "[agent][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-ui-headless")));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    CHECK(Call(Dispatcher, "world_query", {{"world", "ui"}}).Contains("error"));
    const core::Json State = Call(Dispatcher, "engine_state", {{"subsystem", "ui"}});
    REQUIRE(State.Contains("result"));
    CHECK(State["result"]["initialized"] == false);
    Engine.Shutdown();
}

TEST_CASE("The agent reads the UI world and clicks a button through sim_step", "[agent][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-agent-ui");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );

    ResumeGameModule Module;
    // 1920 x 1080 shows the menu at its reference size, so its pixels are the file's.
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-agent-ui", "", 1920, 1080);
    Config.ContentRootDirectory = Content.Path.generic_string();
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the agent UI test");
    }
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/menu.ui.json", Menu));
    REQUIRE(Engine.LoadUiScreen("engine://ui/menu.ui.json"));
    REQUIRE(Engine.StepFrame());
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    const core::Json State = Call(Dispatcher, "engine_state", {{"subsystem", "ui"}});
    REQUIRE(State.Contains("result"));
    const core::Json& Screens = State["result"]["screens"];
    REQUIRE(Screens.Size() == 1u);
    CHECK(Screens[0]["path"] == "engine://ui/menu.ui.json");
    CHECK(Screens[0]["input_mode"] == "menu");

    const core::Json Query = Call(Dispatcher, "world_query", {{"world", "ui"}, {"name", "resume"}});
    REQUIRE(Query.Contains("result"));
    REQUIRE(Query["result"]["entities"].Size() == 1u);
    CHECK(Query["result"]["entities"][0]["components"].Contains("NodeRuntime"));

    const core::Json Click = Call(
        Dispatcher,
        "sim_step",
        {
            {"frames", 3},
            {"inputs",
             core::Json::MakeArray({
                 core::Json{
                     {"keys", core::Json::MakeArray({"MouseLeft"})},
                     {"pointer", core::Json::MakeArray({300.0, 150.0})}
                 },
                 core::Json{{"pointer", core::Json::MakeArray({300.0, 150.0})}},
             })},
        }
    );
    REQUIRE(Click.Contains("result"));
    CHECK(Engine.GetWorld().TryGetResource<ResumeCountResource>()->Resumed == 1u);
    const core::Json AfterClick = Call(Dispatcher, "engine_state", {{"subsystem", "ui"}});
    CHECK(AfterClick["result"]["focus"].IsNull());

    const core::Json Navigate = Call(
        Dispatcher,
        "sim_step",
        {
            {"frames", 2},
            {"inputs", core::Json::MakeArray({core::Json{{"actions", core::Json::MakeArray({"ui_down"})}}})},
        }
    );
    REQUIRE(Navigate.Contains("result"));
    const core::Json Focused = Call(Dispatcher, "engine_state", {{"subsystem", "ui"}});
    CHECK(Focused["result"]["focus"]["name"] == "resume");
    Engine.Shutdown();
}
