#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <string_view>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;
using Catch::Matchers::ContainsSubstring;
using core::Json;

struct LinkTools {
    test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};

    LinkTools() {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-entity-link-names")));
        Engine.GetWorld().Clear();
    }
    ~LinkTools() {
        Engine.Shutdown();
    }
    LinkTools(const LinkTools&) = delete;
    LinkTools& operator=(const LinkTools&) = delete;

    Json Run(std::string_view Tool, const Json& Params) {
        core::Result<Json> Answer = Dispatcher.InvokeMethod(Tool, Params);
        INFO((Answer ? std::string{} : Answer.error().Message));
        REQUIRE(Answer);
        return *std::move(Answer);
    }
    std::string Refusal(std::string_view Tool, const Json& Params) {
        const core::Result<Json> Answer = Dispatcher.InvokeMethod(Tool, Params);
        REQUIRE_FALSE(Answer);
        return Answer.error().Message;
    }
    std::string Spawn(std::string_view Name) {
        return Run(
                   "entity_spawn",
                   {{"name", Name}, {"components", {{"Transform", Json::MakeObject()}}}}
        ).StringOr("uuid");
    }
    Json SpawnLens(const Json& Target) {
        return Run("entity_spawn", {{"name", "Lens"}, {"components", FocusOn(Target)}});
    }
    static Json FocusOn(const Json& Target) {
        return Json{
            {"Transform", Json::MakeObject()},
            {"Camera", Json::MakeObject()},
            {"DepthOfField", {{"focus_target", Target}}}
        };
    }
    static Json FocusOf(const Json& Lens) {
        return Lens["components"]["DepthOfField"]["focus_target"];
    }
};

}  // namespace

TEST_CASE("Agent tools set an entity link by name and show both the uuid and the name", "[agent][links]") {
    LinkTools Tools;
    const std::string Heroine = Tools.Spawn("Heroine");
    const Json Shown{{"uuid", Heroine}, {"name", "Heroine"}};

    const Json ByName = Tools.SpawnLens("Heroine");
    CHECK(Tools.FocusOf(ByName) == Shown);
    CHECK(Tools.FocusOf(Tools.Run("world_query", {{"name", "Lens"}})["entities"][0]) == Shown);

    const auto Patch = [&](const Json& Target) {
        return Tools.FocusOf(
            Tools.Run("entity_patch", {{"uuid", ByName["uuid"]}, {"components", LinkTools::FocusOn(Target)}})
        );
    };
    CHECK(Patch(nullptr).IsNull());
    CHECK(Patch(Heroine) == Shown);
    CHECK(Patch(nullptr).IsNull());
    CHECK(Patch(Shown) == Shown);

    Tools.Run("entity_patch", {{"uuid", Heroine}, {"set_name", "Star"}});
    CHECK(Tools.FocusOf(Tools.Run("world_query", {{"name", "Lens"}})["entities"][0]).StringOr("name") == "Star");

    Tools.Run("entity_despawn", {{"uuid", Heroine}});
    CHECK(
        Tools.FocusOf(Tools.Run("world_query", {{"name", "Lens"}})["entities"][0]) ==
        Json{{"uuid", Heroine}, {"missing", true}}
    );
}

TEST_CASE("Agent tools refuse a name that is not one entity's and change nothing", "[agent][links]") {
    LinkTools Tools;
    const std::string First = Tools.Spawn("Guard");
    const std::string Second = Tools.Spawn("Guard");
    const Json Lens = Tools.SpawnLens(nullptr);
    const auto Refused = [&](const Json& Target) {
        return Tools.Refusal(
            "entity_patch",
            {{"uuid", Lens["uuid"]}, {"set_name", "Changed"}, {"components", LinkTools::FocusOn(Target)}}
        );
    };

    const std::string Shared = Refused("Guard");
    CHECK_THAT(Shared, ContainsSubstring("DepthOfField.focus_target: 2 entities are named 'Guard'"));
    CHECK_THAT(Shared, ContainsSubstring(First));
    CHECK_THAT(Shared, ContainsSubstring(Second));
    CHECK_THAT(Refused("Nobody"), ContainsSubstring("DepthOfField.focus_target: 'Nobody' is neither a uuid nor"));
    CHECK_THAT(Refused(3), ContainsSubstring("DepthOfField.focus_target: expected an entity"));
    CHECK(Tools.Run("world_query", {{"name", "Changed"}})["matched_count"] == 0);

    CHECK(Tools.FocusOf(Tools.SpawnLens(Second)) == Json{{"uuid", Second}, {"name", "Guard"}});
}

TEST_CASE("Agent tools name the entities in link maps and requests", "[agent][links]") {
    LinkTools Tools;
    const std::string Hero = Tools.Spawn("Hero");
    const Json Player = Tools.Run(
        "entity_spawn",
        {{"name", "Show"},
         {"components",
          {{"Transform", Json::MakeObject()}, {"SequencePlayer", {{"bindings", {{"Performer", "Hero"}}}}}}}}
    );
    CHECK(Player["components"]["SequencePlayer"]["bindings"]["Performer"] == Json{{"uuid", Hero}, {"name", "Hero"}});

    const auto Launch = [](const char* Target) {
        return Json{{"type", "TeleportRequest"}, {"fields", {{"target", Target}}}};
    };
    CHECK(Tools.Run("world_send_request", Launch("Hero"))["sent"] == true);
    CHECK_THAT(Tools.Refusal("world_send_request", Launch("Nobody")), ContainsSubstring("target: 'Nobody' is neither"));
}
