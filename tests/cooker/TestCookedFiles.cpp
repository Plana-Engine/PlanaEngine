#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>

#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

#if defined(PLANA_HAS_COOKER)
#include "CookerFiles.h"

namespace {

using namespace plana;

void MakeOld(const std::filesystem::path& File) {
    std::filesystem::last_write_time(File, std::filesystem::last_write_time(File) - 2 * cooker::MinUnlistedAge);
}

[[nodiscard]] core::Uuid HashOf(u64 Number) {
    return {1, Number};
}

[[nodiscard]] std::filesystem::path FileOf(const std::filesystem::path& Cooked, u64 Number) {
    return Cooked / cooker::CookedFileName(HashOf(Number));
}

void Cook(const std::filesystem::path& Cooked, u64 Number) {
    const std::array<u8, 4> Bytes{static_cast<u8>(Number), 2, 3, 4};
    REQUIRE(
        cooker::WriteCookedAsset(
            Cooked,
            "game://textures/door.png",
            asset::AssetKind::Texture,
            HashOf(Number),
            Bytes,
            /*Force=*/false
        )
    );
}

// As if the last look for old files was long ago.
void LookForOldFilesAgain(const std::filesystem::path& Cooked) {
    MakeOld(cooker::ManifestLockFile(Cooked));
    REQUIRE(cooker::UpdateManifest(Cooked, [](core::Json&) {}));
}

}  // namespace

TEST_CASE("A cook removes the cooked files that the manifest has not listed for an hour", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_old_cooked_files");
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    Cook(Cooked, 1);
    MakeOld(FileOf(Cooked, 1));
    LookForOldFilesAgain(Cooked);
    CHECK(std::filesystem::exists(FileOf(Cooked, 1)));

    // A running game may still read the file that the door had until now, however long ago it was cooked.
    Cook(Cooked, 2);
    LookForOldFilesAgain(Cooked);
    CHECK(std::filesystem::exists(FileOf(Cooked, 1)));

    std::filesystem::path Unfinished = FileOf(Cooked, 1);
    Unfinished += ".tmp.42.0";
    const std::filesystem::path NotFromTheCooker = Cooked / "by_hand.passet";
    const std::filesystem::path SourceStamps = Cooked / "source_stamps.json";
    for (const std::filesystem::path& File : {Unfinished, NotFromTheCooker, SourceStamps}) {
        std::ofstream(File) << "{}";
        MakeOld(File);
    }
    MakeOld(FileOf(Cooked, 1));
    // Looking through thousands of files in every cook would slow a build down.
    REQUIRE(cooker::UpdateManifest(Cooked, [](core::Json&) {}));
    CHECK(std::filesystem::exists(FileOf(Cooked, 1)));

    LookForOldFilesAgain(Cooked);
    CHECK_FALSE(std::filesystem::exists(FileOf(Cooked, 1)));
    CHECK_FALSE(std::filesystem::exists(Unfinished));
    CHECK(std::filesystem::exists(FileOf(Cooked, 2)));
    CHECK(std::filesystem::exists(NotFromTheCooker));
    CHECK(std::filesystem::exists(SourceStamps));
    CHECK(test::ReadJsonFile(Cooked / "asset_manifest.json")["assets"].Members().size() == 1u);
    std::filesystem::remove(cooker::ManifestLockFile(Cooked));
}

TEST_CASE("An old cooked file that a cook makes again stays, also before the manifest lists it", "[cooker]") {
    const test::ScopedTemporaryDirectory Temporary("plana_cooked_file_again");
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    Cook(Cooked, 1);
    Cook(Cooked, 2);
    MakeOld(FileOf(Cooked, 1));

    const std::array<u8, 4> Bytes{1, 2, 3, 4};
    const core::Result<cooker::CookedFileWrite> Written =
        cooker::WriteCookedFile(Cooked, HashOf(1), Bytes, /*Force=*/false);
    REQUIRE(Written);
    CHECK(*Written == cooker::CookedFileWrite::SkippedUpToDate);
    LookForOldFilesAgain(Cooked);
    CHECK(std::filesystem::exists(FileOf(Cooked, 1)));
    std::filesystem::remove(cooker::ManifestLockFile(Cooked));
}
#endif
