#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GltfCookJob.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

std::string SanitizeClipIdentifier(std::string_view RawName, usize FallbackIndex) {
    std::string Out;
    Out.reserve(RawName.size());
    for (char Ch : RawName) {
        if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_' ||
            Ch == '-') {
            Out.push_back(Ch);
        } else if (Ch == ' ' || Ch == '.') {
            Out.push_back('_');
        }
    }
    if (Out.empty()) {
        return std::format("clip_{}", FallbackIndex);
    }
    return Out;
}

// Index of Name in AnimationData.ChannelTargetNames (added when missing); 0xFFFF when empty or full.
u16 RegisterTargetName(asset::AnimationAssetData& AnimationData, std::string_view Name) {
    if (Name.empty()) {
        return 0xFFFFu;
    }
    for (usize Index = 0; Index < AnimationData.ChannelTargetNames.size(); ++Index) {
        if (AnimationData.ChannelTargetNames[Index] == Name) {
            return static_cast<u16>(Index);
        }
    }
    if (AnimationData.ChannelTargetNames.size() >= 65534u) {
        return 0xFFFFu;
    }
    const auto Assigned = static_cast<u16>(AnimationData.ChannelTargetNames.size());
    AnimationData.ChannelTargetNames.emplace_back(Name);
    return Assigned;
}

}  // namespace

core::Result<CookedAnimation> CookAnimationData(
    const asset::AnimationAssetData& Animation,
    const core::Uuid& SourceHash
) {
    CookedAnimation Result{};
    if (Animation.Channels.empty() || Animation.KeyframeTimes.empty() || Animation.KeyframeValues.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Animation clip has empty channels or keyframes");
    }

    asset::AnimationHeaderBinaryDescription Hdr{};
    Hdr.DurationSec = std::max(0.0f, Animation.DurationSec);
    Hdr.ChannelCount = static_cast<u32>(Animation.Channels.size());
    Hdr.TotalTimeFloatCount = static_cast<u32>(Animation.KeyframeTimes.size());
    Hdr.TotalValueFloatCount = static_cast<u32>(Animation.KeyframeValues.size());

    core::Json MetaJson{{"clip_name", Animation.ClipName}};
    if (!Animation.SourceAvatarPath.empty()) {
        MetaJson["source_avatar"] = Animation.SourceAvatarPath;
    }
    if (Animation.SourceHipsHeightM > 0.0f) {
        MetaJson["source_hips_height_m"] = Animation.SourceHipsHeightM;
    }
    const std::string MetaText = core::ToCompactJsonText(MetaJson);

    std::string NamesText;
    if (!Animation.ChannelTargetNames.empty()) {
        const core::Json NamesArray = Animation.ChannelTargetNames;
        NamesText = core::ToCompactJsonText(NamesArray);
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationHeader,
            .Payload = core::BytesOf(Hdr),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationChannels,
            .Payload = core::BytesOfArray(Animation.Channels),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationTimes,
            .Payload = core::BytesOfArray(Animation.KeyframeTimes),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationValues,
            .Payload = core::BytesOfArray(Animation.KeyframeValues),
        }
    );
    if (!Animation.CutTimes.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkAnimationCuts,
                .Payload = core::BytesOfArray(Animation.CutTimes),
            }
        );
    }
    if (!NamesText.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkAnimationJointNames,
                .Payload = core::TextBytes(NamesText),
            }
        );
    }
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload = core::TextBytes(MetaText),
        }
    );

    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Animation, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("animation container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;
    return Result;
}

core::Result<void> GltfCookJob::CookAnimations() {
    if (UnifiedNodeToJointIndex.empty() && Gltf.animations.empty()) {
        return {};
    }
    std::unordered_map<std::string, u32> UsedClipIds;
    for (usize AnimationIndex = 0; AnimationIndex < Gltf.animations.size(); ++AnimationIndex) {
        if (core::Result<void> Step = CookAnimation(AnimationIndex, UsedClipIds); !Step) {
            return Step;
        }
    }
    return {};
}

core::Result<void> GltfCookJob::CookAnimation(usize AnimationIndex, std::unordered_map<std::string, u32>& UsedClipIds) {
    const fastgltf::Animation& SourceAnimation = Gltf.animations[AnimationIndex];
    const std::string WantedClipId = SanitizeClipIdentifier(SourceAnimation.name, AnimationIndex);
    std::string ClipId = WantedClipId;
    while (!UsedClipIds.try_emplace(ClipId, 0u).second) {
        ClipId = std::format("{}_{}", WantedClipId, ++UsedClipIds[WantedClipId]);
    }

    asset::AnimationAssetData AnimationData{};
    AnimationData.ClipName = SourceAnimation.name.empty() ? ClipId : SourceAnimation.name;
    AnimationData.LogicalPath = std::format("{}/anim_{}", Prefix, ClipId);
    if (HasCookedAvatar) {
        AnimationData.SourceAvatarPath = Summary.ModelPrefab.AvatarLogicalPath;
        AnimationData.SourceHipsHeightM = CookedAvatar.ReferenceHipsHeightM;
    }

    for (const fastgltf::AnimationChannel& SourceChannel : SourceAnimation.channels) {
        AppendAnimationChannel(SourceAnimation, SourceChannel, AnimationData);
    }

    if (AnimationData.Channels.empty()) {
        return {};
    }

    const core::Result<CookedAnimation> AnimationResult =
        CookAnimationData(AnimationData, core::Uuid::FromName(AnimationData.LogicalPath));
    if (!AnimationResult) {
        return core::Fail(AnimationResult.error());
    }
    if (core::Result<void> Step = SaveCookedContainer(
            AnimationData.LogicalPath,
            asset::AssetKind::Animation,
            AnimationResult->ContentHash,
            AnimationResult->ContainerBytes
        );
        !Step) {
        return Step;
    }
    ++Summary.AnimationsCooked;
    Summary.ModelPrefab.AnimationLogicalPaths.push_back(AnimationData.LogicalPath);
    return {};
}

namespace {

[[nodiscard]] std::optional<asset::AnimationTargetProperty> ToTargetProperty(fastgltf::AnimationPath Path) {
    switch (Path) {
        case fastgltf::AnimationPath::Translation:
            return asset::AnimationTargetProperty::Translation;
        case fastgltf::AnimationPath::Rotation:
            return asset::AnimationTargetProperty::Rotation;
        case fastgltf::AnimationPath::Scale:
            return asset::AnimationTargetProperty::Scale;
        case fastgltf::AnimationPath::Weights:
            break;
    }
    return std::nullopt;
}

// The nodes above a root joint are not in the cooked skeleton, so the joint's own keys take their transform.
struct AncestorTransform {
    core::Mat4 Matrix{1.0f};
    core::Vec3 Translation{0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f};
};

void AppendKeyframeTimes(
    const fastgltf::Asset& Gltf,
    const fastgltf::Accessor& Times,
    asset::AnimationAssetData& AnimationData
) {
    f32 LatestTime = 0.0f;
    fastgltf::iterateAccessor<f32>(Gltf, Times, [&](f32 Time) {
        LatestTime = std::isfinite(Time) ? std::max(LatestTime, Time) : LatestTime;
        AnimationData.KeyframeTimes.push_back(LatestTime);
    });
    AnimationData.DurationSec = std::max(AnimationData.DurationSec, LatestTime);
}

// A cubic spline stores an in-tangent, the value and an out-tangent per key.
[[nodiscard]] bool IsKeyValue(std::size_t Element, bool IsCubic) {
    return !IsCubic || Element % 3u == 1u;
}

void AppendRotationKeys(
    const fastgltf::Asset& Gltf,
    const fastgltf::Accessor& Rotations,
    bool IsCubic,
    const std::optional<AncestorTransform>& Ancestors,
    std::vector<f32>& OutValues
) {
    fastgltf::iterateAccessorWithIndex<glm::vec4>(Gltf, Rotations, [&](glm::vec4 Value, std::size_t Element) {
        if (!IsKeyValue(Element, IsCubic)) {
            return;
        }
        core::Quat Rotation{Value.w, Value.x, Value.y, Value.z};
        const f32 LengthSquared = glm::dot(Rotation, Rotation);
        const bool IsRotation = std::isfinite(LengthSquared) && LengthSquared > 1e-8f;
        Rotation = IsRotation ? glm::normalize(Rotation) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (Ancestors.has_value()) {
            Rotation = glm::normalize(Ancestors->Rotation * Rotation);
        }
        OutValues.insert(OutValues.end(), {Rotation.x, Rotation.y, Rotation.z, Rotation.w});
    });
}

void AppendVectorKeys(
    const fastgltf::Asset& Gltf,
    const fastgltf::Accessor& Vectors,
    bool IsCubic,
    asset::AnimationTargetProperty Property,
    const std::optional<AncestorTransform>& Ancestors,
    std::vector<f32>& OutValues
) {
    const bool IsScale = Property == asset::AnimationTargetProperty::Scale;
    fastgltf::iterateAccessorWithIndex<glm::vec3>(Gltf, Vectors, [&](glm::vec3 Value, std::size_t Element) {
        if (!IsKeyValue(Element, IsCubic)) {
            return;
        }
        core::Vec3 Key = core::IsFiniteVec3(Value) ? Value : core::Vec3{IsScale ? 1.0f : 0.0f};
        if (Ancestors.has_value()) {
            Key = IsScale ? Ancestors->Scale * Key : core::Vec3{Ancestors->Matrix * core::Vec4{Key, 1.0f}};
        }
        OutValues.insert(OutValues.end(), {Key.x, Key.y, Key.z});
    });
}

}  // namespace

void GltfCookJob::AppendAnimationChannel(
    const fastgltf::Animation& SourceAnimation,
    const fastgltf::AnimationChannel& SourceChannel,
    asset::AnimationAssetData& AnimationData
) {
    if (!SourceChannel.nodeIndex.has_value() || SourceChannel.samplerIndex >= SourceAnimation.samplers.size() ||
        *SourceChannel.nodeIndex >= Gltf.nodes.size()) {
        return;
    }
    const usize TargetNode = *SourceChannel.nodeIndex;
    const fastgltf::AnimationSampler& SourceSampler = SourceAnimation.samplers[SourceChannel.samplerIndex];
    if (SourceSampler.inputAccessor >= Gltf.accessors.size() || SourceSampler.outputAccessor >= Gltf.accessors.size()) {
        return;
    }
    const fastgltf::Accessor& TimeAccessor = Gltf.accessors[SourceSampler.inputAccessor];
    const fastgltf::Accessor& OutAccessor = Gltf.accessors[SourceSampler.outputAccessor];
    if (TimeAccessor.count == 0 || TimeAccessor.type != fastgltf::AccessorType::Scalar) {
        return;
    }

    const bool IsCubic = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::CubicSpline);

    if (SourceChannel.path == fastgltf::AnimationPath::Weights) {
        AppendMorphWeightChannel(TargetNode, SourceSampler, TimeAccessor, OutAccessor, IsCubic, AnimationData);
        return;
    }

    const auto JointIt = UnifiedNodeToJointIndex.find(TargetNode);
    if (JointIt == UnifiedNodeToJointIndex.end()) {
        return;
    }

    const std::optional<asset::AnimationTargetProperty> Property = ToTargetProperty(SourceChannel.path);
    const fastgltf::AccessorType ValueType = Property == asset::AnimationTargetProperty::Rotation
        ? fastgltf::AccessorType::Vec4
        : fastgltf::AccessorType::Vec3;
    if (!Property.has_value() || OutAccessor.count != TimeAccessor.count * (IsCubic ? 3u : 1u) ||
        OutAccessor.type != ValueType) {
        return;
    }

    const auto FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const auto FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());
    AppendKeyframeTimes(Gltf, TimeAccessor, AnimationData);
    std::optional<AncestorTransform> Ancestors;
    if (const auto Found = RootJointAncestorPrefix.find(TargetNode); Found != RootJointAncestorPrefix.end()) {
        Ancestors.emplace().Matrix = Found->second;
        DecomposeTrs(Ancestors->Matrix, Ancestors->Translation, Ancestors->Rotation, Ancestors->Scale);
    }
    if (*Property == asset::AnimationTargetProperty::Rotation) {
        AppendRotationKeys(Gltf, OutAccessor, IsCubic, Ancestors, AnimationData.KeyframeValues);
    } else {
        AppendVectorKeys(Gltf, OutAccessor, IsCubic, *Property, Ancestors, AnimationData.KeyframeValues);
    }

    u8 ChannelFlags = asset::AnimationChannelFlags::None;
    u8 HumanoidBoneRaw = 0xFFu;
    if (HasCookedAvatar) {
        const asset::HumanoidBoneId BoneId = CookedAvatar.FindBoneByJointIndex(JointIt->second);
        if (BoneId != asset::HumanoidBoneId::Invalid) {
            ChannelFlags |= asset::AnimationChannelFlags::HasHumanoidBone;
            HumanoidBoneRaw = static_cast<u8>(BoneId);
        }
    }
    const u16 NameIndex = RegisterTargetName(AnimationData, NodeNames[TargetNode]);
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }

    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = JointIt->second,
            .TargetProperty = *Property,
            .Interpolation = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                ? asset::AnimationInterpolation::Step
                : asset::AnimationInterpolation::Linear,
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = HumanoidBoneRaw,
            .SampleCount = static_cast<u32>(TimeAccessor.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>((*Property == asset::AnimationTargetProperty::Rotation) ? 4u : 3u),
            .TargetNameIndex = NameIndex,
        }
    );
}

void GltfCookJob::AppendMorphWeightChannel(
    usize TargetNode,
    const fastgltf::AnimationSampler& SourceSampler,
    const fastgltf::Accessor& TimeAccessor,
    const fastgltf::Accessor& OutAccessor,
    bool IsCubic,
    asset::AnimationAssetData& AnimationData
) {
    const i32 MeshIndex = NodeToMeshIndex[TargetNode];
    if (MeshIndex < 0 || std::cmp_greater_equal(MeshIndex, CookedMeshMorphNames.size()) ||
        CookedMeshMorphNames[static_cast<usize>(MeshIndex)].empty()) {
        return;
    }
    const usize MorphArity = CookedMeshMorphNames[static_cast<usize>(MeshIndex)].size();
    const usize ExpectedFloats = TimeAccessor.count * MorphArity * (IsCubic ? 3u : 1u);
    if (OutAccessor.type != fastgltf::AccessorType::Scalar || OutAccessor.count != ExpectedFloats ||
        MorphArity > 512u) {
        return;
    }

    const u32 FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const u32 FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());

    std::vector<f32> Times(TimeAccessor.count, 0.0f);
    f32 PreviousValidTime = 0.0f;
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, TimeAccessor, [&](f32 Value, std::size_t Index) {
        const f32 SafeT = std::isfinite(Value) ? std::max({PreviousValidTime, 0.0f, Value}) : PreviousValidTime;
        Times[Index] = SafeT;
        PreviousValidTime = SafeT;
        AnimationData.DurationSec = std::max(AnimationData.DurationSec, SafeT);
    });
    AnimationData.KeyframeTimes.insert(AnimationData.KeyframeTimes.end(), Times.begin(), Times.end());

    std::vector<f32> RawWeights(OutAccessor.count, 0.0f);
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, OutAccessor, [&](f32 Value, std::size_t Index) {
        RawWeights[Index] = std::isfinite(Value) ? Value : 0.0f;
    });
    for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
        const usize BaseIndex = IsCubic ? (SampleIndex * 3u + 1u) * MorphArity : SampleIndex * MorphArity;
        for (usize MIndex = 0; MIndex < MorphArity; ++MIndex) {
            AnimationData.KeyframeValues.push_back(RawWeights[BaseIndex + MIndex]);
        }
    }

    const u16 NameIndex = RegisterTargetName(AnimationData, CookedMeshPaths[static_cast<usize>(MeshIndex)]);
    u8 ChannelFlags = asset::AnimationChannelFlags::None;
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }
    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = static_cast<u32>(MeshIndex),
            .TargetProperty = asset::AnimationTargetProperty::MorphWeights,
            .Interpolation = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                ? asset::AnimationInterpolation::Step
                : asset::AnimationInterpolation::Linear,
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = 0xFFu,
            .SampleCount = static_cast<u32>(TimeAccessor.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>(MorphArity),
            .TargetNameIndex = NameIndex,
        }
    );
    return;
}

}  // namespace plana::cooker
