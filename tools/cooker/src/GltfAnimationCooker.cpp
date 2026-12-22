#include <algorithm>
#include <cmath>
#include <format>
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

    asset::AnimationTargetProperty Prop{};
    if (SourceChannel.path == fastgltf::AnimationPath::Translation) {
        Prop = asset::AnimationTargetProperty::Translation;
    } else if (SourceChannel.path == fastgltf::AnimationPath::Rotation) {
        Prop = asset::AnimationTargetProperty::Rotation;
    } else if (SourceChannel.path == fastgltf::AnimationPath::Scale) {
        Prop = asset::AnimationTargetProperty::Scale;
    } else {
        return;
    }

    const usize ExpectedOutCount = IsCubic ? (TimeAccessor.count * 3u) : TimeAccessor.count;
    if (OutAccessor.count != ExpectedOutCount) {
        return;
    }

    bool HasRootPrefix = false;
    core::Mat4 RootPrefixMatrix{1.0f};
    core::Vec3 RootPrefixT{0.0f};
    core::Quat RootPrefixR{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 RootPrefixS{1.0f, 1.0f, 1.0f};
    if (const auto PrefixIt = RootJointAncestorPrefix.find(TargetNode); PrefixIt != RootJointAncestorPrefix.end()) {
        HasRootPrefix = true;
        RootPrefixMatrix = PrefixIt->second;
        DecomposeTrs(RootPrefixMatrix, RootPrefixT, RootPrefixR, RootPrefixS);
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

    if (Prop == asset::AnimationTargetProperty::Rotation) {
        if (OutAccessor.type != fastgltf::AccessorType::Vec4) {
            AnimationData.KeyframeTimes.resize(FirstTime);
            return;
        }
        std::vector<glm::vec4> RawQuats(OutAccessor.count);
        fastgltf::iterateAccessorWithIndex<glm::vec4>(Gltf, OutAccessor, [&](glm::vec4 Value, std::size_t Index) {
            RawQuats[Index] = Value;
        });
        for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
            glm::vec4 Q = IsCubic ? RawQuats[SampleIndex * 3u + 1u] : RawQuats[SampleIndex];
            if (!std::isfinite(Q.x) || !std::isfinite(Q.y) || !std::isfinite(Q.z) || !std::isfinite(Q.w)) {
                Q = glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
            }
            core::Quat QuatValue{Q.w, Q.x, Q.y, Q.z};
            const f32 QLengthSquared = glm::dot(QuatValue, QuatValue);
            QuatValue = (QLengthSquared > 1e-8f) ? glm::normalize(QuatValue) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            if (HasRootPrefix) {
                QuatValue = glm::normalize(RootPrefixR * QuatValue);
            }
            AnimationData.KeyframeValues.push_back(QuatValue.x);
            AnimationData.KeyframeValues.push_back(QuatValue.y);
            AnimationData.KeyframeValues.push_back(QuatValue.z);
            AnimationData.KeyframeValues.push_back(QuatValue.w);
        }
    } else {
        if (OutAccessor.type != fastgltf::AccessorType::Vec3) {
            AnimationData.KeyframeTimes.resize(FirstTime);
            return;
        }
        std::vector<glm::vec3> RawVectors(OutAccessor.count);
        fastgltf::iterateAccessorWithIndex<glm::vec3>(Gltf, OutAccessor, [&](glm::vec3 Value, std::size_t Index) {
            RawVectors[Index] = Value;
        });
        for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
            glm::vec3 V = IsCubic ? RawVectors[SampleIndex * 3u + 1u] : RawVectors[SampleIndex];
            if (!std::isfinite(V.x) || !std::isfinite(V.y) || !std::isfinite(V.z)) {
                V = (Prop == asset::AnimationTargetProperty::Scale) ? glm::vec3{1.0f, 1.0f, 1.0f}
                                                                    : glm::vec3{0.0f, 0.0f, 0.0f};
            }
            if (HasRootPrefix) {
                if (Prop == asset::AnimationTargetProperty::Translation) {
                    V = core::Vec3{RootPrefixMatrix * core::Vec4{V, 1.0f}};
                } else {
                    V = RootPrefixS * V;
                }
            }
            AnimationData.KeyframeValues.push_back(V.x);
            AnimationData.KeyframeValues.push_back(V.y);
            AnimationData.KeyframeValues.push_back(V.z);
        }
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
            .TargetProperty = Prop,
            .Interpolation = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                ? asset::AnimationInterpolation::Step
                : asset::AnimationInterpolation::Linear,
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = HumanoidBoneRaw,
            .SampleCount = static_cast<u32>(TimeAccessor.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>((Prop == asset::AnimationTargetProperty::Rotation) ? 4u : 3u),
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
