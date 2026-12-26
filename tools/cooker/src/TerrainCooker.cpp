#include "plana/cooker/TerrainCooker.h"

#include <stb_image.h>

#include <array>
#include <filesystem>
#include <format>
#include <memory>
#include <system_error>
#include <vector>

#include "CookerFiles.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/Terrain.h"
#include "plana/core/AssetPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::cooker {

namespace {

constexpr u32 OnlyFirstLayer = 0x000000FFu;

struct StbFree {
    void operator()(void* Pixels) const noexcept {
        stbi_image_free(Pixels);
    }
};

[[nodiscard]] core::Error ImageError(std::string_view Suffix) {
    const char* const Reason = stbi_failure_reason();
    return core::Error{
        .Code = core::ErrorCode::InvalidData,
        .Message = std::format("{}: {}", Suffix, Reason != nullptr ? Reason : "it is not an image")
    };
}

[[nodiscard]] core::Result<void> ReadHeights(std::span<const u8> Png, asset::TerrainAssetData& Terrain) {
    const auto Length = static_cast<i32>(Png.size());
    if (stbi_is_16_bit_from_memory(Png.data(), Length) == 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "{}: it needs 16 bits per pixel; with 8 the ground would climb in steps",
                core::TerrainHeightsSuffix
            )
        );
    }
    i32 Width = 0;
    i32 Height = 0;
    i32 Channels = 0;
    const std::unique_ptr<stbi_us, StbFree> Pixels{
        stbi_load_16_from_memory(Png.data(), Length, &Width, &Height, &Channels, 1)
    };
    if (Pixels == nullptr) {
        return core::Fail(ImageError(core::TerrainHeightsSuffix));
    }
    Terrain.Header.SampleCountX = static_cast<u32>(Width);
    Terrain.Header.SampleCountZ = static_cast<u32>(Height);
    const usize SampleCount = static_cast<usize>(Width) * static_cast<usize>(Height);
    Terrain.Heights.assign(Pixels.get(), Pixels.get() + SampleCount);
    return {};
}

[[nodiscard]] core::Result<void> ReadLayers(std::span<const u8> Png, asset::TerrainAssetData& Terrain) {
    i32 Width = 0;
    i32 Height = 0;
    i32 Channels = 0;
    const std::unique_ptr<stbi_uc, StbFree> Pixels{
        stbi_load_from_memory(Png.data(), static_cast<i32>(Png.size()), &Width, &Height, &Channels, 4)
    };
    if (Pixels == nullptr) {
        return core::Fail(ImageError(core::TerrainLayersSuffix));
    }
    const core::UVec2 Size{static_cast<u32>(Width), static_cast<u32>(Height)};
    if (Size != core::UVec2{Terrain.Header.SampleCountX, Terrain.Header.SampleCountZ}) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "{} is {} x {}, but {} is {} x {}",
                core::TerrainLayersSuffix,
                Size.x,
                Size.y,
                core::TerrainHeightsSuffix,
                Terrain.Header.SampleCountX,
                Terrain.Header.SampleCountZ
            )
        );
    }
    const bool HasFourthLayer = Channels == 4;
    for (usize Sample = 0; Sample < Terrain.LayerWeightsRgba8.size(); ++Sample) {
        const std::span<const u8> Rgba{Pixels.get() + (4u * Sample), 4u};
        const u32 Fourth = HasFourthLayer ? static_cast<u32>(Rgba[3]) << 24u : 0u;
        Terrain.LayerWeightsRgba8[Sample] =
            static_cast<u32>(Rgba[0]) | static_cast<u32>(Rgba[1]) << 8u | static_cast<u32>(Rgba[2]) << 16u | Fourth;
    }
    return {};
}

}  // namespace

core::Result<TerrainDescription> ParseTerrainDescription(std::string_view JsonText) {
    const core::Result<core::Json> Root = core::Json::Parse(JsonText);
    if (!Root) {
        return core::Fail(Root.error());
    }
    TerrainDescription Description{};
    core::JsonObjectReader Reader(*Root, "terrain");
    Reader.ReadRequired("cell_size_m", Description.CellSizeM);
    Reader.ReadRequired("lowest_m", Description.LowestM);
    Reader.ReadRequired("highest_m", Description.HighestM);
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    return Description;
}

core::Result<asset::TerrainAssetData> MakeTerrain(
    const TerrainDescription& Description,
    std::span<const u8> HeightsPng,
    std::span<const u8> LayersPng
) {
    asset::TerrainAssetData Terrain{};
    Terrain.Header.CellSizeM = Description.CellSizeM;
    Terrain.Header.LowestM = Description.LowestM;
    Terrain.Header.HighestM = Description.HighestM;
    if (const core::Result<void> Read = ReadHeights(HeightsPng, Terrain); !Read) {
        return core::Fail(Read.error());
    }
    if (const core::Result<void> Checked = asset::CheckTerrainHeader(Terrain.Header); !Checked) {
        return core::Fail(Checked.error());
    }
    Terrain.LayerWeightsRgba8.assign(Terrain.Heights.size(), OnlyFirstLayer);
    if (!LayersPng.empty()) {
        if (const core::Result<void> Read = ReadLayers(LayersPng, Terrain); !Read) {
            return core::Fail(Read.error());
        }
    }
    return Terrain;
}

bool IsTerrainFileName(std::string_view FileName) {
    const std::string Lower = ToLowerAscii(FileName);
    return Lower.size() > core::TerrainFileSuffix.size() && Lower.ends_with(core::TerrainFileSuffix);
}

core::Result<TerrainCookSummary> CookTerrainFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    std::string_view LogicalKey,
    bool Force
) {
    const std::string Stem{InputPhysicalPath.substr(0, InputPhysicalPath.size() - core::TerrainFileSuffix.size())};
    TerrainCookSummary Summary{
        .LogicalKey = LogicalKey.empty() ? "engine://terrain/" + PathToUtf8(Utf8ToPath(InputPhysicalPath).filename())
                                         : std::string(LogicalKey)
    };
    if (!HasContentRoot(Summary.LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Summary.LogicalKey));
    }
    const core::Result<std::vector<u8>> Text = platform::ReadFileBytes(Utf8ToPath(InputPhysicalPath));
    if (!Text) {
        return core::Fail(Text.error());
    }
    const core::Result<TerrainDescription> Description = ParseTerrainDescription(core::AsText(*Text));
    if (!Description) {
        return core::Fail(Description.error());
    }
    const std::string HeightsFile = Stem + std::string(core::TerrainHeightsSuffix);
    const core::Result<std::vector<u8>> Heights = platform::ReadFileBytes(Utf8ToPath(HeightsFile));
    if (!Heights) {
        return core::Fail(Heights.error());
    }
    Summary.CompanionFiles.push_back(HeightsFile);
    std::vector<u8> Layers;
    const std::string LayersFile = Stem + std::string(core::TerrainLayersSuffix);
    const std::filesystem::path LayersPath = Utf8ToPath(LayersFile);
    std::error_code Error;
    if (std::filesystem::exists(LayersPath, Error)) {
        core::Result<std::vector<u8>> Read = platform::ReadFileBytes(LayersPath);
        if (!Read) {
            return core::Fail(Read.error());
        }
        Layers = *std::move(Read);
        Summary.CompanionFiles.push_back(LayersFile);
    }

    const core::Result<asset::TerrainAssetData> Terrain = MakeTerrain(*Description, *Heights, Layers);
    if (!Terrain) {
        return core::Fail(Terrain.error());
    }
    const std::array<asset::AssetChunkWriteInput, 3> Chunks = {{
        {.ChunkId = asset::ChunkTerrainHeader, .Payload = core::BytesOf(Terrain->Header)},
        {.ChunkId = asset::ChunkTerrainHeights, .Payload = core::BytesOfArray(Terrain->Heights)},
        {.ChunkId = asset::ChunkTerrainLayers, .Payload = core::BytesOfArray(Terrain->LayerWeightsRgba8)},
    }};
    const core::Uuid SourceHash = asset::ComputeContentHash128(*Heights);
    const core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Terrain, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error());
    }
    core::Result<CookedFile> Written = WriteCookedAsset(
        Utf8ToPath(OutputCookedPhysicalDirectory),
        Summary.LogicalKey,
        asset::AssetKind::Terrain,
        Container->ContentHash,
        Container->Bytes,
        Force
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.CookedRelativePath = std::move(Written->CookedRelativePath);
    Summary.ManifestPath = std::move(Written->ManifestPath);
    Summary.SkippedUpToDate = Written->SkippedUpToDate;
    Summary.SampleCountX = Terrain->Header.SampleCountX;
    Summary.SampleCountZ = Terrain->Header.SampleCountZ;
    return Summary;
}

}  // namespace plana::cooker
