#include "plana/cooker/MmdRigCooker.h"

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::cooker {

namespace {

// `extras.mmd` as scripts/convert_pmx_to_gltf.py writes it. Node fields are glTF node indices.
struct MmdBoneSource {
    std::optional<u32> Node;
    bool AfterPhysics = false;
    i64 Layer = 0;
};

struct MmdIkLinkSource {
    std::optional<u32> Node;
    std::optional<core::Vec3> LimitMin;
    std::optional<core::Vec3> LimitMax;
};

struct MmdIkSource {
    std::optional<u32> Node;
    std::optional<u32> Target;
    u32 LoopCount = 40;
    f32 LimitAngle = 2.0f;
    std::vector<MmdIkLinkSource> Links;
};

struct MmdAppendSource {
    std::optional<u32> Node;
    std::optional<u32> Source;
    f32 Ratio = 1.0f;
    bool Rotation = false;
    bool Translation = false;
    bool Local = false;
};

struct MmdSource {
    std::vector<MmdBoneSource> Bones;
    std::vector<MmdIkSource> Ik;
    std::vector<MmdAppendSource> Append;
};

// Keys of the converter's format that the rig does not use, named one by one so a misspelled key still fails: names
// (`name_sjis` and `morphs` are read by VmdCooker, `name` is for people) and tables kept for later readers.
void SkipKeysReadElsewhere(core::JsonObjectReader& Reader, std::initializer_list<std::string_view> Keys) {
    for (const std::string_view Key : Keys) {
        (void)Reader.Find(Key);
    }
}

void ReadMmdSource(core::JsonObjectReader& Reader, MmdSource& Out) {
    SkipKeysReadElsewhere(Reader, {"version", "source", "rigid_bodies", "joints", "morphs"});
    Reader.ReadArray("bones", Out.Bones, [](core::JsonObjectReader& Bone, MmdBoneSource& Parsed) {
        SkipKeysReadElsewhere(Bone, {"name", "name_sjis"});
        Bone.Read("node", Parsed.Node);
        Bone.Read("after_physics", Parsed.AfterPhysics);
        Bone.Read("layer", Parsed.Layer);
    });
    Reader.ReadArray("ik", Out.Ik, [](core::JsonObjectReader& Ik, MmdIkSource& Parsed) {
        SkipKeysReadElsewhere(Ik, {"name"});
        Ik.Read("node", Parsed.Node);
        Ik.Read("target", Parsed.Target);
        Ik.Read("loop_count", Parsed.LoopCount);
        Ik.Read("limit_angle", Parsed.LimitAngle);
        Ik.ReadArray("links", Parsed.Links, [](core::JsonObjectReader& Link, MmdIkLinkSource& ParsedLink) {
            Link.Read("node", ParsedLink.Node);
            Link.Read("limit_min", ParsedLink.LimitMin);
            Link.Read("limit_max", ParsedLink.LimitMax);
        });
    });
    Reader.ReadArray("append", Out.Append, [](core::JsonObjectReader& Append, MmdAppendSource& Parsed) {
        SkipKeysReadElsewhere(Append, {"name"});
        Append.Read("node", Parsed.Node);
        Append.Read("source", Parsed.Source);
        Append.Read("ratio", Parsed.Ratio);
        Append.Read("rotation", Parsed.Rotation);
        Append.Read("translation", Parsed.Translation);
        Append.Read("local", Parsed.Local);
    });
}

// Nodes outside the cooked skeleton have no joint.
[[nodiscard]] std::optional<u32> JointOfNode(
    const std::optional<u32>& Node,
    const std::unordered_map<usize, u32>& NodeToJoint
) {
    if (!Node) {
        return std::nullopt;
    }
    const auto Found = NodeToJoint.find(*Node);
    return Found == NodeToJoint.end() ? std::nullopt : std::optional<u32>(Found->second);
}

// Deform order: after-physics bones last, then by deform layer, then by PMX index (stable).
std::vector<u32> BuildEvaluationOrder(
    std::span<const MmdBoneSource> Bones,
    const std::unordered_map<usize, u32>& NodeToJoint
) {
    struct OrderKey {
        bool AfterPhysics = false;
        i64 Layer = 0;
        usize Index = 0;
        u32 Joint = 0;
    };
    std::vector<OrderKey> Order;
    for (usize Index = 0; Index < Bones.size(); ++Index) {
        if (const std::optional<u32> Joint = JointOfNode(Bones[Index].Node, NodeToJoint)) {
            Order.push_back(
                OrderKey{
                    .AfterPhysics = Bones[Index].AfterPhysics,
                    .Layer = Bones[Index].Layer,
                    .Index = Index,
                    .Joint = *Joint
                }
            );
        }
    }
    std::ranges::sort(Order, [](const OrderKey& Lhs, const OrderKey& Rhs) {
        return std::tie(Lhs.AfterPhysics, Lhs.Layer, Lhs.Index) < std::tie(Rhs.AfterPhysics, Rhs.Layer, Rhs.Index);
    });
    std::vector<u32> Joints;
    Joints.reserve(Order.size());
    for (const OrderKey& Key : Order) {
        Joints.push_back(Key.Joint);
    }
    return Joints;
}

// A chain whose IK joint, effector or any link is outside the cooked skeleton is dropped. A link limit needs both
// limit_min and limit_max.
std::optional<asset::MmdIkChainDescription> BuildIkChain(
    const MmdIkSource& Source,
    const std::unordered_map<usize, u32>& NodeToJoint
) {
    const std::optional<u32> IkJoint = JointOfNode(Source.Node, NodeToJoint);
    const std::optional<u32> Effector = JointOfNode(Source.Target, NodeToJoint);
    if (!IkJoint || !Effector || Source.Links.empty()) {
        return std::nullopt;
    }
    asset::MmdIkChainDescription Chain{};
    Chain.IkJoint = *IkJoint;
    Chain.EffectorJoint = *Effector;
    Chain.LoopCount = std::clamp(Source.LoopCount, 1u, 1024u);
    Chain.LimitAngle = Source.LimitAngle > 0.0f ? Source.LimitAngle : 2.0f;
    for (const MmdIkLinkSource& LinkSource : Source.Links) {
        const std::optional<u32> LinkJoint = JointOfNode(LinkSource.Node, NodeToJoint);
        if (!LinkJoint) {
            return std::nullopt;
        }
        asset::MmdIkLinkDescription Link{.Joint = *LinkJoint};
        if (LinkSource.LimitMin && LinkSource.LimitMax) {
            Link.HasLimit = true;
            Link.LimitMin = *LinkSource.LimitMin;
            Link.LimitMax = *LinkSource.LimitMax;
        }
        Chain.Links.push_back(Link);
    }
    return Chain;
}

asset::MmdRigData BuildRig(const MmdSource& Source, const std::unordered_map<usize, u32>& NodeToJoint) {
    asset::MmdRigData Rig{};
    Rig.EvaluationOrder = BuildEvaluationOrder(Source.Bones, NodeToJoint);
    for (const MmdIkSource& Ik : Source.Ik) {
        if (std::optional<asset::MmdIkChainDescription> Chain = BuildIkChain(Ik, NodeToJoint)) {
            Rig.IkChains.push_back(std::move(*Chain));
        }
    }
    for (const MmdAppendSource& Append : Source.Append) {
        const std::optional<u32> Joint = JointOfNode(Append.Node, NodeToJoint);
        const std::optional<u32> SourceJoint = JointOfNode(Append.Source, NodeToJoint);
        if (Joint && SourceJoint && *Joint != *SourceJoint && (Append.Rotation || Append.Translation)) {
            Rig.Appends.push_back(
                asset::MmdAppendDescription{
                    .Joint = *Joint,
                    .Source = *SourceJoint,
                    .Ratio = Append.Ratio,
                    .Rotation = Append.Rotation,
                    .Translation = Append.Translation,
                    .Local = Append.Local,
                }
            );
        }
    }
    return Rig;
}

}  // namespace

core::Result<asset::MmdRigData> BuildMmdRigFromGltfExtras(
    const core::Json& GltfJson,
    const std::unordered_map<usize, u32>& NodeToJoint
) {
    // The glTF root and `extras` carry keys of other tools; `extras.mmd` is ours and is read strictly.
    core::JsonObjectReader Gltf(GltfJson, "", core::JsonObjectReader::UnknownKeys::Allow);
    std::optional<MmdSource> Source;
    std::string MmdError;
    Gltf.ReadObject("extras", [&Source, &MmdError](core::JsonObjectReader& Extras) {
        if (const core::Json* Mmd = Extras.Find("mmd")) {
            core::JsonObjectReader Reader(*Mmd, Extras.ChildPath("mmd"));
            ReadMmdSource(Reader, Source.emplace());
            (void)Reader.Finish(MmdError);
        }
    });
    if (std::string Error; !Gltf.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    if (!MmdError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(MmdError));
    }
    if (!Source) {
        return asset::MmdRigData{};
    }
    return BuildRig(*Source, NodeToJoint);
}

}  // namespace plana::cooker
