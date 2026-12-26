#include <array>
#include <catch2/catch_test_macros.hpp>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"

namespace {

using namespace plana;

core::Result<void> RenameNameToTitle(core::Json& Root) {
    const core::Json* const Name = Root.Find("Name");
    if (Name == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "name: missing");
    }
    Root["Title"] = *Name;
    Root.Erase("Name");
    return {};
}

core::Result<void> AddVolume(core::Json& Root) {
    Root["Volume"] = 1.0;
    return {};
}

constexpr std::array<core::SchemaUpgradeStep, 2> Steps = {&RenameNameToTitle, &AddVolume};

}  // namespace

TEST_CASE("UpgradeSchemaVersion runs the steps from a file's version up to the current one", "[core]") {
    STATIC_CHECK(core::CurrentSchemaVersion(Steps) == 3);
    STATIC_CHECK(core::CurrentSchemaVersion({}) == 1);

    core::Json OldFile{{"SchemaVersion", 1}, {"Name", "slot"}};
    REQUIRE(core::UpgradeSchemaVersion(OldFile, Steps));
    CHECK(OldFile == core::Json{{"SchemaVersion", 3}, {"Title", "slot"}, {"Volume", 1.0}});

    core::Json MiddleFile{{"SchemaVersion", 2}, {"Title", "slot"}};
    REQUIRE(core::UpgradeSchemaVersion(MiddleFile, Steps));
    CHECK(MiddleFile == core::Json{{"SchemaVersion", 3}, {"Title", "slot"}, {"Volume", 1.0}});

    core::Json CurrentFile{{"SchemaVersion", 3}, {"Title", "slot"}, {"Volume", 0.5}};
    const core::Json CurrentBefore = CurrentFile;
    REQUIRE(core::UpgradeSchemaVersion(CurrentFile, Steps));
    CHECK(CurrentFile == CurrentBefore);
}

TEST_CASE(
    "UpgradeSchemaVersion refuses newer, unversioned and unconvertible files and leaves them as they were",
    "[core]"
) {
    core::Json NewerFile{{"SchemaVersion", 4}, {"Title", "slot"}};
    const core::Result<void> Newer = core::UpgradeSchemaVersion(NewerFile, Steps);
    REQUIRE_FALSE(Newer);
    CHECK(Newer.error().Code == core::ErrorCode::Unsupported);

    for (const core::Json& Unversioned :
         {core::Json{{"Title", "slot"}},
          core::Json{{"SchemaVersion", 0}},
          core::Json{{"SchemaVersion", "1"}},
          core::Json{{"SchemaVersion", 1.5}},
          core::Json::MakeArray()}) {
        core::Json File = Unversioned;
        const core::Result<void> Upgraded = core::UpgradeSchemaVersion(File, Steps);
        REQUIRE_FALSE(Upgraded);
        CHECK(Upgraded.error().Code == core::ErrorCode::InvalidData);
    }

    core::Json Broken{{"SchemaVersion", 1}, {"Title", "slot"}};
    const core::Json BrokenBefore = Broken;
    const core::Result<void> Failed = core::UpgradeSchemaVersion(Broken, Steps);
    REQUIRE_FALSE(Failed);
    CHECK(Failed.error().Code == core::ErrorCode::InvalidData);
    CHECK(Failed.error().Message == "SchemaVersion 1 -> 2: name: missing");
    CHECK(Broken == BrokenBefore);
}
