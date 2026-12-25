#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GltfCookJob.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/AsciiText.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

[[nodiscard]] std::string SanitizeClipIdentifier(std::string_view RawName, usize FallbackIndex) {
    std::string Identifier;
    for (const char Character : RawName) {
        if (core::IsAsciiLetterOrDigit(Character) || Character == '_' || Character == '-') {
            Identifier.push_back(Character);
        } else if (Character == ' ' || Character == '.') {
            Identifier.push_back('_');
        }
    }
    return Identifier.empty() ? std::format("clip_{}", FallbackIndex) : Identifier;
}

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
    const auto Add = [&Chunks](u32 ChunkId, std::span<const u8> Payload) {
        Chunks.push_back(asset::AssetChunkWriteInput{.ChunkId = ChunkId, .Payload = Payload});
    };
    Add(asset::ChunkAnimationHeader, core::BytesOf(Hdr));
    Add(asset::ChunkAnimationChannels, core::BytesOfArray(Animation.Channels));
    Add(asset::ChunkAnimationTimes, core::BytesOfArray(Animation.KeyframeTimes));
    Add(asset::ChunkAnimationValues, core::BytesOfArray(Animation.KeyframeValues));
    if (!Animation.CutTimes.empty()) {
        Add(asset::ChunkAnimationCuts, core::BytesOfArray(Animation.CutTimes));
    }
    if (!NamesText.empty()) {
        Add(asset::ChunkAnimationJointNames, core::TextBytes(NamesText));
    }
    Add(asset::ChunkJsonMetadata, core::TextBytes(MetaText));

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
        AnimationData.SourceAvatarPath = Summary.Model.AvatarLogicalPath;
        AnimationData.SourceHipsHeightM = CookedAvatar.ReferenceHipsHeightM;
    }

    WarnAboutUnplayedNodes(SourceAnimation, AnimationData.LogicalPath);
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
    Summary.Model.AnimationLogicalPaths.push_back(AnimationData.LogicalPath);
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

[[nodiscard]] std::optional<AnimationChannelSource> FindChannelSource(
    const fastgltf::Asset& Gltf,
    const fastgltf::Animation& Animation,
    const fastgltf::AnimationChannel& Channel
) {
    if (!Channel.nodeIndex.has_value() || *Channel.nodeIndex >= Gltf.nodes.size() ||
        Channel.samplerIndex >= Animation.samplers.size()) {
        return std::nullopt;
    }
    const fastgltf::AnimationSampler& Sampler = Animation.samplers[Channel.samplerIndex];
    if (Sampler.inputAccessor >= Gltf.accessors.size() || Sampler.outputAccessor >= Gltf.accessors.size()) {
        return std::nullopt;
    }
    const fastgltf::Accessor& Times = Gltf.accessors[Sampler.inputAccessor];
    if (Times.count == 0 || Times.type != fastgltf::AccessorType::Scalar) {
        return std::nullopt;
    }
    return AnimationChannelSource{
        .TargetNode = *Channel.nodeIndex,
        .Times = Times,
        .Values = Gltf.accessors[Sampler.outputAccessor],
        .Interpolation = Sampler.interpolation,
    };
}

// The cooked clip has no tangents, so a cubic spline is played as straight lines between its keys.
[[nodiscard]] asset::AnimationInterpolation ToCookedInterpolation(fastgltf::AnimationInterpolation Interpolation) {
    return Interpolation == fastgltf::AnimationInterpolation::Step ? asset::AnimationInterpolation::Step
                                                                   : asset::AnimationInterpolation::Linear;
}

}  // namespace

// A cooked clip moves skeleton joints and morphs only.
void GltfCookJob::WarnAboutUnplayedNodes(
    const fastgltf::Animation& SourceAnimation,
    const std::string& ClipPath
) const {
    std::set<std::string_view> Unplayed;
    for (const fastgltf::AnimationChannel& Channel : SourceAnimation.channels) {
        if (Channel.path != fastgltf::AnimationPath::Weights && Channel.nodeIndex.has_value() &&
            *Channel.nodeIndex < NodeNames.size() && !UnifiedNodeToJointIndex.contains(*Channel.nodeIndex)) {
            Unplayed.insert(NodeNames[*Channel.nodeIndex]);
        }
    }
    if (Unplayed.empty()) {
        return;
    }
    std::string Names;
    for (const std::string_view Name : Unplayed) {
        Names += std::format("{}'{}'", Names.empty() ? "" : ", ", Name);
    }
    PLANA_LOG_WARN(
        "Clip '{}' does not move {}: only joints of a skin can be animated, so skin the mesh to them",
        ClipPath,
        Names
    );
}

void GltfCookJob::AppendAnimationChannel(
    const fastgltf::Animation& SourceAnimation,
    const fastgltf::AnimationChannel& SourceChannel,
    asset::AnimationAssetData& AnimationData
) {
    const std::optional<AnimationChannelSource> Source = FindChannelSource(Gltf, SourceAnimation, SourceChannel);
    if (!Source) {
        PLANA_LOG_WARN("A channel of '{}' is left out: no node, sampler or key times", AnimationData.LogicalPath);
        return;
    }
    if (SourceChannel.path == fastgltf::AnimationPath::Weights) {
        AppendMorphWeightChannel(*Source, AnimationData);
    } else {
        AppendJointChannel(*Source, SourceChannel.path, AnimationData);
    }
}

void GltfCookJob::AppendJointChannel(
    const AnimationChannelSource& Source,
    fastgltf::AnimationPath Path,
    asset::AnimationAssetData& AnimationData
) {
    const auto JointIt = UnifiedNodeToJointIndex.find(Source.TargetNode);
    const std::optional<asset::AnimationTargetProperty> Property = ToTargetProperty(Path);
    if (JointIt == UnifiedNodeToJointIndex.end() || !Property.has_value()) {
        return;
    }
    const bool IsRotation = *Property == asset::AnimationTargetProperty::Rotation;
    if (Source.Values.count != Source.Times.count * Source.ValuesPerKey() ||
        Source.Values.type != (IsRotation ? fastgltf::AccessorType::Vec4 : fastgltf::AccessorType::Vec3)) {
        PLANA_LOG_WARN(
            "A channel of '{}' for node '{}' is left out: its values do not fit its {} key times",
            AnimationData.LogicalPath,
            NodeNames[Source.TargetNode],
            Source.Times.count
        );
        return;
    }

    const auto FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const auto FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());
    AppendKeyframeTimes(Gltf, Source.Times, AnimationData);
    std::optional<AncestorTransform> Ancestors;
    if (const auto Found = RootJointAncestorPrefix.find(Source.TargetNode); Found != RootJointAncestorPrefix.end()) {
        Ancestors.emplace().Matrix = Found->second;
        DecomposeTrs(Ancestors->Matrix, Ancestors->Translation, Ancestors->Rotation, Ancestors->Scale);
    }
    if (IsRotation) {
        AppendRotationKeys(Gltf, Source.Values, Source.IsCubic(), Ancestors, AnimationData.KeyframeValues);
    } else {
        AppendVectorKeys(Gltf, Source.Values, Source.IsCubic(), *Property, Ancestors, AnimationData.KeyframeValues);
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
    const u16 NameIndex = RegisterTargetName(AnimationData, NodeNames[Source.TargetNode]);
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }

    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = JointIt->second,
            .TargetProperty = *Property,
            .Interpolation = ToCookedInterpolation(Source.Interpolation),
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = HumanoidBoneRaw,
            .SampleCount = static_cast<u32>(Source.Times.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>(IsRotation ? 4u : 3u),
            .TargetNameIndex = NameIndex,
        }
    );
}

void GltfCookJob::AppendMorphWeightChannel(
    const AnimationChannelSource& Source,
    asset::AnimationAssetData& AnimationData
) {
    const i32 NodeMesh = NodeToMeshIndex[Source.TargetNode];
    if (NodeMesh < 0 || std::cmp_greater_equal(NodeMesh, CookedMeshes.size())) {
        return;
    }
    const CookedGltfMesh& Mesh = CookedMeshes[static_cast<usize>(NodeMesh)];
    const usize MorphCount = Mesh.MorphNames.size();
    const usize KeyCount = Source.Times.count;
    if (MorphCount == 0u || MorphCount > 512u || Source.Values.type != fastgltf::AccessorType::Scalar ||
        Source.Values.count != KeyCount * MorphCount * Source.ValuesPerKey()) {
        PLANA_LOG_WARN(
            "A morph channel of '{}' for '{}' is left out: its values do not fit {} morphs (1 to 512)",
            AnimationData.LogicalPath,
            Mesh.LogicalPath,
            MorphCount
        );
        return;
    }

    const u32 FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const u32 FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());

    AppendKeyframeTimes(Gltf, Source.Times, AnimationData);
    std::vector<f32> Weights(Source.Values.count, 0.0f);
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, Source.Values, [&](f32 Value, std::size_t Index) {
        Weights[Index] = std::isfinite(Value) ? Value : 0.0f;
    });
    for (usize Key = 0; Key < KeyCount; ++Key) {
        const usize Row = Source.IsCubic() ? (Key * 3u) + 1u : Key;
        const auto First = Weights.begin() + static_cast<std::ptrdiff_t>(Row * MorphCount);
        AnimationData.KeyframeValues
            .insert(AnimationData.KeyframeValues.end(), First, First + static_cast<std::ptrdiff_t>(MorphCount));
    }

    const u16 NameIndex = RegisterTargetName(AnimationData, Mesh.LogicalPath);
    u8 ChannelFlags = asset::AnimationChannelFlags::None;
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }
    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = static_cast<u32>(NodeMesh),
            .TargetProperty = asset::AnimationTargetProperty::MorphWeights,
            .Interpolation = ToCookedInterpolation(Source.Interpolation),
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = 0xFFu,
            .SampleCount = static_cast<u32>(Source.Times.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>(MorphCount),
            .TargetNameIndex = NameIndex,
        }
    );
}

}  // namespace plana::cooker
