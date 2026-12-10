#include <catch2/catch_test_macros.hpp>
#include <string>

#include "AgentToolParams.h"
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
