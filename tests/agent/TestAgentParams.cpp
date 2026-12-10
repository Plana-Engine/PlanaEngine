#include <catch2/catch_test_macros.hpp>
#include <string>

#include "AgentToolParams.h"
#include "JsonSchemaCheck.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

}  // namespace

TEST_CASE("Agent params reader returns defaults, typed values and the first error", "[agent][params]") {
    const core::Json Params{
        {"name", "Crate"},
        {"visible", true},
        {"limit", 42},
        {"speed", 0.5},
        {"empty", nullptr},
    };

    SECTION("present values and defaults") {
        agent::AgentParamsReader Reader(Params);
        CHECK(Reader.ReadString("name") == "Crate");
        CHECK(Reader.ReadString("missing", "fallback") == "fallback");
        CHECK(Reader.ReadString("empty", "null is absent") == "null is absent");
        CHECK(Reader.ReadBool("visible", false));
        CHECK(Reader.ReadBool("missing", true));
        CHECK(Reader.ReadU64("limit", 1u) == 42u);
        CHECK(Reader.ReadU32("missing", 7u) == 7u);
        CHECK(Reader.ReadF32("speed", 1.0f) == 0.5f);
        CHECK(Reader.ReadF64("missing", 2.0) == 2.0);
        CHECK(Reader.Finish().has_value());
    }

    SECTION("the first wrong value is the error, later reads return their default") {
        agent::AgentParamsReader Reader(Params);
        CHECK(Reader.ReadBool("name", true));
        CHECK(Reader.ReadU64("limit", 3u) == 3u);
        const core::Result<void> Read = Reader.Finish();
        REQUIRE_FALSE(Read.has_value());
        CHECK(Read.error().Code == core::ErrorCode::InvalidData);
        CHECK(Read.error().Message == "'name' must be a boolean");
    }

    SECTION("each type names what it needs") {
        const auto FirstError = [&Params](auto Read) {
            agent::AgentParamsReader Reader(Params);
            Read(Reader);
            const core::Result<void> Finished = Reader.Finish();
            REQUIRE_FALSE(Finished.has_value());
            return Finished.error().Message;
        };
        CHECK(FirstError([](agent::AgentParamsReader& Reader) {
                  (void)Reader.ReadString("limit");
              }) == "'limit' must be a string");
        CHECK(FirstError([](agent::AgentParamsReader& Reader) {
                  (void)Reader.ReadU64("speed", 0u);
              }) == "'speed' must be a non-negative integer");
        CHECK(FirstError([](agent::AgentParamsReader& Reader) {
                  (void)Reader.ReadF32("name", 0.0f);
              }) == "'name' must be a finite number");
        CHECK(FirstError([](agent::AgentParamsReader& Reader) {
                  (void)Reader.ReadF64("visible", 0.0);
              }) == "'visible' must be a finite number");
        CHECK(FirstError([](agent::AgentParamsReader& Reader) {
                  Reader.Fail("custom check");
                  Reader.Fail("ignored second error");
              }) == "custom check");
    }

    SECTION("u32 refuses values past its range") {
        const core::Json Large{{"count", 5000000000ULL}};
        agent::AgentParamsReader Reader(Large);
        CHECK(Reader.ReadU32("count", 9u) == 9u);
        const core::Result<void> Read = Reader.Finish();
        REQUIRE_FALSE(Read.has_value());
        CHECK(Read.error().Message == "'count' exceeds 32-bit unsigned range");
    }
}

TEST_CASE("Agent target entity resolves by uuid or a unique name", "[agent][params]") {
    world::World TargetWorld;
    const world::EntityId Crate = TargetWorld.Spawn("Crate");
    (void)TargetWorld.Spawn("Twin");
    (void)TargetWorld.Spawn("Twin");
    const std::string CrateUuid = TargetWorld.GetUuid(Crate).ToString();

    const core::Result<world::EntityId> ByUuid = agent::ResolveTargetEntity(TargetWorld, {{"uuid", CrateUuid}});
    REQUIRE(ByUuid.has_value());
    CHECK(*ByUuid == Crate);
    const core::Result<world::EntityId> ByName = agent::ResolveTargetEntity(TargetWorld, {{"name", "Crate"}});
    REQUIRE(ByName.has_value());
    CHECK(*ByName == Crate);

    const auto CodeOf = [&TargetWorld](const core::Json& Params) {
        const core::Result<world::EntityId> Resolved = agent::ResolveTargetEntity(TargetWorld, Params);
        REQUIRE_FALSE(Resolved.has_value());
        return Resolved.error().Code;
    };
    CHECK(CodeOf({{"uuid", 3}}) == core::ErrorCode::InvalidData);
    CHECK(CodeOf({{"uuid", "not-a-uuid"}}) == core::ErrorCode::InvalidData);
    CHECK(CodeOf({{"uuid", "00000000-0000-0000-0000-00000000abcd"}}) == core::ErrorCode::NotFound);
    CHECK(CodeOf({{"name", false}}) == core::ErrorCode::InvalidData);
    CHECK(CodeOf({{"name", "Nobody"}}) == core::ErrorCode::NotFound);
    CHECK(CodeOf(core::Json::MakeObject()) == core::ErrorCode::InvalidData);

    const core::Result<world::EntityId> Ambiguous = agent::ResolveTargetEntity(TargetWorld, {{"name", "Twin"}});
    REQUIRE_FALSE(Ambiguous.has_value());
    CHECK(Ambiguous.error().Message.starts_with("2 entities are named 'Twin'"));
}

TEST_CASE("Agent params schema check names the path of the first mismatch", "[agent][params]") {
    const core::Json Schema{
        {"type", "object"},
        {"properties",
         {
             {"name", {{"type", "string"}}},
             {"mode", {{"enum", {"Lit", "Unlit"}}}},
             {"speed", {{"type", "number"}, {"minimum", 0.0}, {"maximum", 10.0}}},
             {"keys", {{"type", "array"}, {"minItems", 1}, {"maxItems", 2}, {"items", {{"type", "string"}}}}},
             {"extra", {{"type", "object"}, {"additionalProperties", {{"type", "integer"}}}}},
         }},
        {"required", {"name"}},
        {"additionalProperties", false},
    };
    const auto Check = [&](const core::Json& Value) {
        return agent::CheckJsonAgainstSchema(Value, Schema, "params");
    };
    const auto ExpectError = [&](const core::Json& Value, const std::string& Message) {
        const core::Result<void> Checked = Check(Value);
        REQUIRE_FALSE(Checked);
        CHECK(Checked.error().Code == core::ErrorCode::InvalidData);
        CHECK(Checked.error().Message == Message);
    };

    CHECK(Check({{"name", "a"}, {"mode", "Lit"}, {"speed", 10.0}, {"keys", {"w"}}, {"extra", {{"n", 3}}}}));
    CHECK(agent::CheckJsonAgainstSchema(5, core::Json(), "params"));  // no schema: anything goes
    ExpectError(core::Json::MakeObject(), "params is missing required 'name'");
    ExpectError({{"name", 1}}, R"(params.name must be of type "string" (got integer))");
    ExpectError({{"name", "a"}, {"mode", "Toon"}}, R"(params.mode must be one of ["Lit","Unlit"] (got "Toon"))");
    ExpectError({{"name", "a"}, {"speed", -1.0}}, "params.speed must be >= 0 (got -1)");
    ExpectError({{"name", "a"}, {"speed", 11.0}}, "params.speed must be <= 10 (got 11)");
    ExpectError({{"name", "a"}, {"keys", core::Json::MakeArray()}}, "params.keys needs at least 1 items (got 0)");
    ExpectError({{"name", "a"}, {"keys", {"a", "b", "c"}}}, "params.keys allows at most 2 items (got 3)");
    ExpectError({{"name", "a"}, {"keys", {"a", 2}}}, R"(params.keys[1] must be of type "string" (got integer))");
    ExpectError({{"name", "a"}, {"extra", {{"n", "x"}}}}, R"(params.extra.n must be of type "integer" (got string))");
    ExpectError(
        {{"name", "a"}, {"colour", 1}},
        "params has unknown key 'colour' (allowed: extra, keys, mode, name, speed)"
    );
}
