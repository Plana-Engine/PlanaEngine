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
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Menu = R"({
  "SchemaVersion": 5,
  "Screen": "menu",
  "InputMode": "menu",
  "Entities": [
    {"Name": "resume", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "100px"},
      "Panel": {"Style": "button"},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "menu.resume"}}}
  ]
})";

struct ResumeCountResource {
    static constexpr std::string_view ResourceName = "ResumeCount";
    u32 Resumed = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ResumeCountResource>("Test game resource: menu.resume actions heard.")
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

TEST_CASE("Without graphics the agent's UI queries still read the UI", "[agent][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-ui-headless")));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    CHECK(Call(Dispatcher, "world_query", {{"World", "ui"}}).Contains("result"));
    const core::Json State = Call(Dispatcher, "engine_state", {{"Subsystem", "ui"}});
    REQUIRE(State.Contains("result"));
    CHECK_FALSE(State["result"].Contains("Initialized"));
    CHECK(State["result"].Contains("Screens"));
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
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the agent UI test");
    }
    REQUIRE(Engine.GetVfs().WriteTextAtomic("engine://ui/menu.ui.json", Menu));
    REQUIRE(Engine.LoadUiScreen("engine://ui/menu.ui.json"));
    REQUIRE(Engine.StepFrame());
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    const core::Json State = Call(Dispatcher, "engine_state", {{"Subsystem", "ui"}});
    REQUIRE(State.Contains("result"));
    const core::Json& Screens = State["result"]["Screens"];
    REQUIRE(Screens.Size() == 1u);
    CHECK(Screens[0]["Path"] == "engine://ui/menu.ui.json");
    CHECK(Screens[0]["InputMode"] == "menu");

    const core::Json Query = Call(Dispatcher, "world_query", {{"World", "ui"}, {"Name", "resume"}});
    REQUIRE(Query.Contains("result"));
    REQUIRE(Query["result"]["Entities"].Size() == 1u);
    CHECK(Query["result"]["Entities"][0]["Components"].Contains("NodeRuntime"));

    const core::Json Click = Call(
        Dispatcher,
        "sim_step",
        {
            {"Frames", 3},
            {"Inputs",
             core::Json::MakeArray({
                 core::Json{
                     {"Keys", core::Json::MakeArray({"MouseLeft"})},
                     {"Pointer", core::Json::MakeArray({300.0, 150.0})}
                 },
                 core::Json{{"Pointer", core::Json::MakeArray({300.0, 150.0})}},
             })},
        }
    );
    REQUIRE(Click.Contains("result"));
    CHECK(Engine.GetWorld().TryGetResource<ResumeCountResource>()->Resumed == 1u);
    const core::Json AfterClick = Call(Dispatcher, "engine_state", {{"Subsystem", "ui"}});
    CHECK(AfterClick["result"]["Focus"].IsNull());

    const core::Json Navigate = Call(
        Dispatcher,
        "sim_step",
        {
            {"Frames", 2},
            {"Inputs", core::Json::MakeArray({core::Json{{"Actions", core::Json::MakeArray({"ui_down"})}}})},
        }
    );
    REQUIRE(Navigate.Contains("result"));
    const core::Json Focused = Call(Dispatcher, "engine_state", {{"Subsystem", "ui"}});
    CHECK(Focused["result"]["Focus"]["Name"] == "resume");
    Engine.Shutdown();
}

TEST_CASE("The agent types into the game's text field through sim_step", "[agent][ui]") {
    constexpr const char* NameEntry = R"({
      "SchemaVersion": 5,
      "Screen": "name_entry",
      "InputMode": "menu",
      "Entities": [
        {"Name": "name", "Components": {
          "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "60px",
                   "OverflowX": "Scroll"},
          "Panel": {"Style": "text_input"},
          "Button": {"Style": "text_input"},
          "TextInput": {"Style": "text_input", "MaxCharacters": 20},
          "ScrollPosition": {}}},
        {"Name": "value", "Components": {
          "Node": {"FlexShrinkFactor": 0},
          "Text": {"Key": "name.placeholder", "Style": "body"},
          "TextLayout": {"LineBreak": "NoWrap"},
          "ChildOf": {"Parent": "name"}}}
      ]
    })";
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana-agent-typing");
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-agent-typing", "", 1920, 1080);
    Config.GameContentRootDirectory = GameRoot.Path.generic_string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the agent typing test");
    }
    REQUIRE(Engine.GetVfs().WriteTextAtomic("game://ui/name.ui.json", NameEntry));
    REQUIRE(Engine.LoadUiScreen("game://ui/name.ui.json"));
    REQUIRE(Engine.StepFrame());
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Step = [&](core::Json Inputs) {
        u64 Frames = 1;
        for (const core::Json& Input : Inputs.Elements()) {
            Frames += Input["Repeat"].AsU64().value_or(1u);
        }
        const core::Json Done = Call(Dispatcher, "sim_step", {{"Frames", Frames}, {"Inputs", std::move(Inputs)}});
        INFO(core::ToCompactJsonText(Done));
        REQUIRE(Done.Contains("result"));
    };
    const auto ReadField = [&] {
        const core::Json Query = Call(Dispatcher, "world_query", {{"World", "ui"}, {"Name", "name"}});
        INFO(core::ToCompactJsonText(Query));
        const core::Json& Entity = Query["result"]["Entities"][0];
        return Entity["Components"]["TextInput"].StringOr("Text");
    };
    const core::Json At = core::Json::MakeArray({300.0, 130.0});

    Step(core::Json::MakeArray({core::Json{{"TypedText", "lost"}}}));
    CHECK(ReadField().empty());

    Step(
        core::Json::MakeArray({
            core::Json{{"Keys", core::Json::MakeArray({"MouseLeft"})}, {"Pointer", At}},
            core::Json{{"Pointer", At}},
            core::Json{{"TypedText", "프라나 ab"}, {"Repeat", 3}},
        })
    );
    CHECK(ReadField() == "프라나 ab");

    // A held key edits once, like the first press of a real one.
    Step(core::Json::MakeArray({core::Json{{"Keys", core::Json::MakeArray({"Backspace"})}, {"Repeat", 5}}}));
    CHECK(ReadField() == "프라나 a");
    Engine.Shutdown();
}
