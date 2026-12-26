#if defined(PLANA_HAS_COOKER)

#include <lodepng.h>

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "TestTerrain.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/Terrain.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/TerrainCooker.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

using namespace plana;

namespace {

std::vector<u8> GrayPng16(const asset::TerrainAssetData& Terrain) {
    std::vector<u8> BigEndian;
    for (const u16 Height : Terrain.Heights) {
        BigEndian.push_back(static_cast<u8>(Height >> 8u));
        BigEndian.push_back(static_cast<u8>(Height & 0xFFu));
    }
    std::vector<u8> Png;
    REQUIRE(
        lodepng::encode(Png, BigEndian, Terrain.Header.SampleCountX, Terrain.Header.SampleCountZ, LCT_GREY, 16) == 0
    );
    return Png;
}

std::vector<u8> LayersPng(const asset::TerrainAssetData& Terrain, u32 Width) {
    std::vector<u8> Rgb;
    for (const u32 Weights : Terrain.LayerWeightsRgba8) {
        for (const u32 Shift : {0u, 8u, 16u}) {
            Rgb.push_back(static_cast<u8>((Weights >> Shift) & 0xFFu));
        }
    }
    std::vector<u8> Png;
    const u32 Height = static_cast<u32>(Rgb.size() / 3u) / Width;
    REQUIRE(lodepng::encode(Png, Rgb, Width, Height, LCT_RGB) == 0);
    return Png;
}

void WriteBytes(const std::filesystem::path& Path, const std::vector<u8>& Bytes) {
    std::ofstream(Path, std::ios::binary)
        .write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
}

constexpr cooker::TerrainDescription HillsDescription{.CellSizeM = 1.0f, .LowestM = -2.0f, .HighestM = 12.0f};

}  // namespace

TEST_CASE("A cooked terrain keeps the heights and layers of its images", "[cooker][terrain]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Temporary("plana_terrain_cook");
    const asset::TerrainAssetData Hills = test::MakeHills();
    std::ofstream(Temporary.Path / "hills.terrain.json") << R"({"cell_size_m": 1.0, "lowest_m": -2, "highest_m": 12})";
    WriteBytes(Temporary.Path / "hills.terrain.heights.png", GrayPng16(Hills));
    WriteBytes(Temporary.Path / "hills.terrain.layers.png", LayersPng(Hills, Hills.Header.SampleCountX));

    const std::string Input = (Temporary.Path / "hills.terrain.json").string();
    const std::string Output = (Temporary.Path / "cooked").string();
    const std::string Stamp = (Temporary.Path / "hills.stamp").string();
    const std::array<std::string_view, 8>
        Arguments{"--input", Input, "--output", Output, "--prefix", "engine://hills.terrain.json", "--stamp", Stamp};
    REQUIRE(cooker::RunCookerCli(Arguments) == 0);
    const std::string FilesRead = test::ValueOf(platform::ReadFileText(Stamp + ".d"));
    CHECK(FilesRead.contains("hills.terrain.heights.png"));
    CHECK(FilesRead.contains("hills.terrain.layers.png"));

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    {
        const asset::TerrainLease Lease = Assets.LoadTerrainSync("engine://hills.terrain.json");
        const asset::TerrainAssetPtr Cooked = Assets.GetTerrain(Lease.Get());
        REQUIRE(Cooked != nullptr);
        CHECK(Cooked->Header == Hills.Header);
        CHECK(Cooked->Heights == Hills.Heights);
        CHECK(Cooked->LayerWeightsRgba8 == Hills.LayerWeightsRgba8);
    }
    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Images that do not make a terrain are refused", "[cooker][terrain]") {
    const asset::TerrainAssetData Hills = test::MakeHills();
    const std::vector<u8> Heights = GrayPng16(Hills);
    CHECK(cooker::MakeTerrain(HillsDescription, Heights, {}));

    // 8 bits per pixel, and one that is not as large as the heights.
    CHECK_FALSE(cooker::MakeTerrain(HillsDescription, LayersPng(Hills, 65u), {}));
    CHECK_FALSE(cooker::MakeTerrain(HillsDescription, Heights, LayersPng(Hills, 129u)));
    CHECK_FALSE(cooker::ParseTerrainDescription(R"({"cell_size_m": 1.0, "lowest_m": 0})"));
}

#endif
