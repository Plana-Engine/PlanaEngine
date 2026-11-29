#pragma once

#include <memory>
#include <string>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::asset {

struct MeshAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const MeshAssetHandle&) const noexcept = default;
};

struct TextureAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const TextureAssetHandle&) const noexcept = default;
};

struct MaterialAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation != 0; }
    constexpr bool operator==(const MaterialAssetHandle&) const noexcept = default;
};

enum class AssetLoadState : u8 {
    Unloaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
};

[[nodiscard]] constexpr const char* AssetLoadStateToString(AssetLoadState State) noexcept {
    switch (State) {
        case AssetLoadState::Unloaded:
            return "Unloaded";
        case AssetLoadState::Loading:
            return "Loading";
        case AssetLoadState::Ready:
            return "Ready";
        case AssetLoadState::Failed:
            return "Failed";
        default:
            return "Unknown";
    }
}

struct ChunkReadResult {
    bool Success = false;
    u64 OffsetBytes = 0;
    std::vector<u8> Bytes;
};

struct MeshAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    MeshHeaderBinaryDesc Header{};
    std::vector<SubmeshBinaryDesc> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    std::vector<PbrStaticVertex> Vertices;
    std::vector<ExtraMeshVertex> ExtraVertices;
    std::vector<u32> Indices;

    [[nodiscard]] bool HasExtraAttributes() const noexcept {
        return (Header.VertexFlags & MeshVertexFlags::HasExtraStream) != 0 &&
               ExtraVertices.size() == Vertices.size();
    }
};

struct TextureMipPayload {
    u32 MipLevel = 0;
    u32 ArrayLayer = 0;
    u32 Width = 1;
    u32 Height = 1;
    std::vector<u8> Pixels;
};

struct TextureAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    TextureHeaderBinaryDesc Header{};
    std::vector<TextureMipPayload> Mips;
};

struct MaterialAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    MaterialBinaryDesc Desc{};
    std::string AlbedoTexturePath;
    std::string NormalTexturePath;
    std::string OrmTexturePath;
    std::string EmissiveTexturePath;
    std::string CustomTexturePath;
};

struct CookedModelNodeDesc {
    std::string Name;
    core::Mat4 LocalToModel{1.0f};
    std::string MeshLogicalPath;
    std::vector<std::string> MaterialSlotPaths;
};

struct CookedModelEntry {
    std::string SourceLogicalPath;
    std::vector<CookedModelNodeDesc> Nodes;
};

using MeshAssetPtr = std::shared_ptr<const MeshAssetData>;
using TextureAssetPtr = std::shared_ptr<const TextureAssetData>;
using MaterialAssetPtr = std::shared_ptr<const MaterialAssetData>;

}  // namespace plana::asset
