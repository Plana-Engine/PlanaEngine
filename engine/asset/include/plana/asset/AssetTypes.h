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

    [[nodiscard]] i32 FindMorphTargetIndex(std::string_view TargetName) const noexcept {
        for (usize Index = 0; Index < MorphTargetNames.size(); ++Index) {
            if (MorphTargetNames[Index] == TargetName) {
                return static_cast<i32>(Index);
            }
        }
        return -1;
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

struct MaterialAssetData {
    std::string LogicalPath;
    // Material name in the source glTF (what `<model>.cook.json` rules match). Empty for materials cooked before
    // the cooker recorded it.
    std::string SourceName;
    core::Uuid ContentHash{};
    MaterialBinaryDescription Description{};
    std::string AlbedoTexturePath;
    std::string NormalTexturePath;
    std::string OrmTexturePath;
    std::string EmissiveTexturePath;
    std::string CustomTexturePath;
    std::string RampTexturePath;
    std::string FaceSdfTexturePath;
    std::string MatCapTexturePath;
};

struct SkeletonJointDescription {
    std::string Name;
    i32 ParentIndex = -1;
    core::Vec3 BindTranslation{0.0f, 0.0f, 0.0f};
    core::Quat BindRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 BindScale{1.0f, 1.0f, 1.0f};
    core::Mat4 InverseBindMatrix{1.0f};
};

// MMD rig of a skeleton converted from PMX (scripts/convert_pmx_to_gltf.py `extras.mmd`, cooked into
// ChunkSkeletonMmdRig). Joint indices refer to SkeletonAssetData::Joints; angles are radians in the engine frame.
struct MmdIkLinkDescription {
    u32 Joint = 0;
    bool HasLimit = false;
    // Euler XYZ (R = Rx * Ry * Rz) bounds of the link's local rotation.
    core::Vec3 LimitMin{0.0f, 0.0f, 0.0f};
    core::Vec3 LimitMax{0.0f, 0.0f, 0.0f};
};

struct MmdIkChainDescription {
    // The IK bone (its position is the goal) and the bone that must reach it.
    u32 IkJoint = 0;
    u32 EffectorJoint = 0;
    u32 LoopCount = 40;
    // Largest rotation per link and iteration (radians).
    f32 LimitAngle = 2.0f;
    // Effector side first (PMX order).
    std::vector<MmdIkLinkDescription> Links;
};

// Append ("付与") bone: Joint also gets Ratio x the Source joint's rotation and / or translation.
struct MmdAppendDescription {
    u32 Joint = 0;
    u32 Source = 0;
    f32 Ratio = 1.0f;
    bool Rotation = false;
    bool Translation = false;
    // Take the source's own local motion instead of its append-accumulated one.
    bool Local = false;
};

struct MmdRigData {
    // Rig joints in MMD deform order (after-physics flag, deform layer, PMX index): appends and IK solve in it.
    std::vector<u32> EvaluationOrder;
    std::vector<MmdIkChainDescription> IkChains;
    std::vector<MmdAppendDescription> Appends;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return EvaluationOrder.empty();
    }
};

struct SkeletonAssetData {
    std::string LogicalPath;
    core::Uuid ContentHash{};
    u32 RootJointIndex = 0;
    std::vector<SkeletonJointDescription> Joints;
    // Empty unless the skeleton came from a PMX conversion.
    MmdRigData MmdRig;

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
    // ChunkAnimationCuts (ascending seconds); empty for clips without discontinuities.
    std::vector<f32> CutTimes;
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

}  // namespace plana::asset
