// Player files carry a schema_version and are brought up to date in C++ (plana/core/SchemaUpgrade.h).

#include <array>
#include <catch2/catch_test_macros.hpp>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"

namespace {

using namespace plana;

// v1 -> v2: "name" becomes "title".
core::Result<void> RenameNameToTitle(core::Json& Root) {
    const core::Json* const Name = Root.Find("name");
    if (Name == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "name: missing");
    }
    Root["title"] = *Name;
    (void)Root.Erase("name");
    return {};
}

// v2 -> v3: adds "volume" at its old fixed value.
core::Result<void> AddVolume(core::Json& Root) {
    Root["volume"] = 1.0;
    return {};
}

constexpr std::array<core::SchemaUpgradeStep, 2> Steps = {&RenameNameToTitle, &AddVolume};

}  // namespace

TEST_CASE("UpgradeSchemaVersion runs the steps from a file's version up to the current one", "[core]") {
    STATIC_CHECK(core::CurrentSchemaVersion(Steps) == 3);
    STATIC_CHECK(core::CurrentSchemaVersion({}) == 1);

    core::Json OldFile{{"schema_version", 1}, {"name", "slot"}};
    REQUIRE(core::UpgradeSchemaVersion(OldFile, Steps));
    CHECK(OldFile == core::Json{{"schema_version", 3}, {"title", "slot"}, {"volume", 1.0}});

    core::Json MiddleFile{{"schema_version", 2}, {"title", "slot"}};
    REQUIRE(core::UpgradeSchemaVersion(MiddleFile, Steps));
    CHECK(MiddleFile == core::Json{{"schema_version", 3}, {"title", "slot"}, {"volume", 1.0}});

    core::Json CurrentFile{{"schema_version", 3}, {"title", "slot"}, {"volume", 0.5}};
    const core::Json CurrentBefore = CurrentFile;
    REQUIRE(core::UpgradeSchemaVersion(CurrentFile, Steps));
    CHECK(CurrentFile == CurrentBefore);
}

TEST_CASE(
    "UpgradeSchemaVersion refuses newer, unversioned and unconvertible files and leaves them as they were",
    "[core]"
) {
    core::Json NewerFile{{"schema_version", 4}, {"title", "slot"}};
    const core::Result<void> Newer = core::UpgradeSchemaVersion(NewerFile, Steps);
    REQUIRE_FALSE(Newer);
    CHECK(Newer.error().Code == core::ErrorCode::Unsupported);

    for (const core::Json& Unversioned :
         {core::Json{{"title", "slot"}},
          core::Json{{"schema_version", 0}},
          core::Json{{"schema_version", "1"}},
          core::Json{{"schema_version", 1.5}},
          core::Json::MakeArray()}) {
        core::Json File = Unversioned;
        const core::Result<void> Upgraded = core::UpgradeSchemaVersion(File, Steps);
        REQUIRE_FALSE(Upgraded);
        CHECK(Upgraded.error().Code == core::ErrorCode::InvalidData);
    }

    // The first step fails: nothing changes, and the error names the step.
    core::Json Broken{{"schema_version", 1}, {"title", "slot"}};
    const core::Json BrokenBefore = Broken;
    const core::Result<void> Failed = core::UpgradeSchemaVersion(Broken, Steps);
    REQUIRE_FALSE(Failed);
    CHECK(Failed.error().Code == core::ErrorCode::InvalidData);
    CHECK(Failed.error().Message == "schema_version 1 -> 2: name: missing");
    CHECK(Broken == BrokenBefore);
}
