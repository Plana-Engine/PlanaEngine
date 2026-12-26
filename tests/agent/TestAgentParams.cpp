#include <catch2/catch_test_macros.hpp>
#include <string>

#include "CommandTargets.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

}  // namespace

TEST_CASE("Agent target entity resolves by uuid or by the name of one entity", "[agent][params]") {
    world::World TargetWorld;
    const world::EntityId Crate = TargetWorld.Spawn("Crate");
    const std::string CrateUuid = TargetWorld.GetUuid(Crate).ToString();

    const core::Result<world::EntityId> ByUuid = agent::ResolveTargetEntity(TargetWorld, CrateUuid);
    REQUIRE(ByUuid.has_value());
    CHECK(*ByUuid == Crate);
    CHECK(test::ValueOf(agent::ResolveTargetEntity(TargetWorld, "Crate")) == Crate);

    const auto CodeOf = [&TargetWorld](std::string_view Uuid) {
        const core::Result<world::EntityId> Resolved = agent::ResolveTargetEntity(TargetWorld, Uuid);
        REQUIRE_FALSE(Resolved.has_value());
        return Resolved.error().Code;
    };
    CHECK(CodeOf("not-a-uuid") == core::ErrorCode::InvalidData);
    CHECK(CodeOf("00000000-0000-0000-0000-00000000abcd") == core::ErrorCode::NotFound);
    CHECK(CodeOf("") == core::ErrorCode::InvalidData);

    using TargetCodec = core::FieldCodec<agent::EntityTargetParams>;
    const core::Result<agent::EntityTargetParams> NotText = TargetCodec::FromJson({{"uuid", 3}});
    REQUIRE_FALSE(NotText.has_value());
    CHECK(NotText.error().Code == core::ErrorCode::InvalidData);
    const core::Result<agent::EntityTargetParams> ByName = TargetCodec::FromJson({{"name", "Crate"}});
    REQUIRE_FALSE(ByName.has_value());
    CHECK(ByName.error().Message.find("unknown field 'name' (known: uuid)") != std::string::npos);
}
