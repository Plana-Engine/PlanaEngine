#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::asset {

struct MeshAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const MeshAssetHandle&) const noexcept = default;
};

struct TextureAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const TextureAssetHandle&) const noexcept = default;
};

struct MaterialAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const MaterialAssetHandle&) const noexcept = default;
};

struct SkeletonAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const SkeletonAssetHandle&) const noexcept = default;
};

struct AnimationAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const AnimationAssetHandle&) const noexcept = default;
};

struct TerrainAssetHandle {
    u32 Index = 0;
    u32 Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }
    constexpr bool operator==(const TerrainAssetHandle&) const noexcept = default;
};

enum class AssetLoadState : u8 {
    Unloaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
};

struct ChunkReadResult {
    bool Success = false;
    u64 OffsetBytes = 0;
    std::vector<u8> Bytes;
};

struct MeshAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    MeshHeaderBinaryDescription Header{};
    std::vector<SubmeshBinaryDescription> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    std::vector<PbrStaticVertex> Vertices;
    std::vector<ExtraMeshVertex> ExtraVertices;
    std::vector<SkinnedVertexBinary> SkinVertices;
    std::vector<std::string> MorphTargetNames;
    std::vector<f32> DefaultMorphWeights;
    std::vector<MorphDeltaVertexBinary> MorphDeltas;
    std::vector<u32> Indices;
    // None when nothing glows.
    std::optional<MeshEmissionBinary> Emission;

    [[nodiscard]] bool HasExtraAttributes() const noexcept {
        return (Header.VertexFlags & MeshVertexFlags::HasExtraStream) != 0 && ExtraVertices.size() == Vertices.size();
    }

    [[nodiscard]] bool HasSkinning() const noexcept {
        return (Header.VertexFlags & MeshVertexFlags::HasSkinning) != 0 && SkinVertices.size() == Vertices.size();
    }

    [[nodiscard]] bool HasMorphTargets() const noexcept {
        return (Header.VertexFlags & MeshVertexFlags::HasMorphTargets) != 0 && Header.MorphTargetCount > 0 &&
            MorphDeltas.size() == static_cast<usize>(Header.MorphTargetCount) * Vertices.size();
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
    TextureHeaderBinaryDescription Header{};
    std::vector<TextureMipPayload> Mips;
};

inline constexpr usize MaxMaterialLayers = 4;
// The texture of each slot; empty where the material has none.
struct MaterialTexturePaths {
    std::array<std::string, core::EnumValues<MaterialTextureSlot>.size()> BySlot;

    [[nodiscard]] std::string& operator[](MaterialTextureSlot Slot) noexcept {
        return BySlot[static_cast<usize>(Slot)];
    }
    [[nodiscard]] const std::string& operator[](MaterialTextureSlot Slot) const noexcept {
        return BySlot[static_cast<usize>(Slot)];
    }
};

struct MaterialAssetData {
    std::string LogicalPath;
    std::string SourceName;
    core::Uuid ContentHash{};
    MaterialBinaryDescription Description{};
    MaterialTexturePaths TexturePaths;
    std::string CustomShaderPath;
    // Whole materials that the custom shader mixes. Only a material made at run time has them, such as a terrain's.
    std::array<std::string, MaxMaterialLayers> LayerMaterialPaths;
};

struct SkeletonJointDescription {
    std::string Name;
    i32 ParentIndex = -1;
    core::Vec3 BindTranslation{0.0f, 0.0f, 0.0f};
    core::Quat BindRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 BindScale{1.0f, 1.0f, 1.0f};
    core::Mat4 InverseBindMatrix{1.0f};
};

struct MmdIkLinkDescription {
    u32 Joint = 0;
    bool HasLimit = false;
    core::Vec3 LimitMin{0.0f, 0.0f, 0.0f};
    core::Vec3 LimitMax{0.0f, 0.0f, 0.0f};
};

struct MmdIkChainDescription {
    u32 IkJoint = 0;
    u32 EffectorJoint = 0;
    u32 LoopCount = 40;
    f32 LimitAngle = 2.0f;
    std::vector<MmdIkLinkDescription> Links;
};

struct MmdAppendDescription {
    u32 Joint = 0;
    u32 Source = 0;
    f32 Ratio = 1.0f;
    bool Rotation = false;
    bool Translation = false;
    bool Local = false;
};

struct MmdRigData {
    std::vector<u32> EvaluationOrder;
    std::vector<MmdIkChainDescription> IkChains;
    std::vector<MmdAppendDescription> Appends;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return EvaluationOrder.empty();
    }
};

// The hanging cloth of a model. Its vertices move the drawn mesh as joints that stand after the skeleton's own.
struct ClothAssetData {
    std::vector<ClothVertexBinary> Vertices;
    std::vector<u32> Indices;
    std::vector<ClothUnderlayBinary> Underlay;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Vertices.empty();
    }
};

struct SkeletonAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    u32 RootJointIndex = 0;
    std::vector<SkeletonJointDescription> Joints;
    MmdRigData MmdRig;
    ClothAssetData Cloth;

    [[nodiscard]] i32 FindJointIndexByName(std::string_view JointName) const noexcept {
        for (usize Index = 0; Index < Joints.size(); ++Index) {
            if (Joints[Index].Name == JointName) {
                return static_cast<i32>(Index);
            }
        }
        return -1;
    }
};

struct AnimationAssetData {
    std::string LogicalPath;
    std::string ClipName;
    std::string SourceAvatarPath;
    core::Uuid ContentHash{};
    f32 DurationSec = 0.0f;
    f32 SourceHipsHeightM = 0.0f;
    std::vector<AnimationChannelBinaryDescription> Channels;
    std::vector<std::string> ChannelTargetNames;
    std::vector<f32> KeyframeTimes;
    std::vector<f32> KeyframeValues;
    std::vector<f32> CutTimes;
};

// The heights and the layer weights of a terrain at the corners of its cells, one after another along +X, then +Z. Its
// middle is the origin.
struct TerrainAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    TerrainHeaderBinaryDescription Header{};
    std::vector<u16> Heights;  // from Header.LowestM at 0 to Header.HighestM at 65535
    std::vector<u32> LayerWeightsRgba8;  // red is the first layer
};

struct CookedModelNodeDescription {
    std::string Name;
    core::Mat4 LocalToModel{1.0f};
    std::string MeshLogicalPath;
    std::string SkeletonLogicalPath;
    std::vector<std::string> MaterialSlotPaths;
};

struct CookedModelEntry {
    std::string SourceLogicalPath;
    std::string SkeletonLogicalPath;
    std::string AvatarLogicalPath;
    std::vector<std::string> AnimationLogicalPaths;
    std::vector<CookedModelNodeDescription> Nodes;
};

using MeshAssetPtr = std::shared_ptr<const MeshAssetData>;
using TextureAssetPtr = std::shared_ptr<const TextureAssetData>;
using MaterialAssetPtr = std::shared_ptr<const MaterialAssetData>;
using SkeletonAssetPtr = std::shared_ptr<const SkeletonAssetData>;
using AnimationAssetPtr = std::shared_ptr<const AnimationAssetData>;
using TerrainAssetPtr = std::shared_ptr<const TerrainAssetData>;

}  // namespace plana::asset
