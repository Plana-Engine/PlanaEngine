#include "plana/cooker/MmdRigCooker.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <tuple>
#include <vector>

namespace plana::cooker {

namespace {

[[nodiscard]] std::optional<u32> JointOfNode(
    const nlohmann::json& Entry,
    const char* Key,
    const std::unordered_map<usize, u32>& NodeToJoint
) {
    const auto It = Entry.find(Key);
    if (It == Entry.end() || !It->is_number_unsigned()) {
        return std::nullopt;
    }
    const auto Found = NodeToJoint.find(It->get<usize>());
    if (Found == NodeToJoint.end()) {
        return std::nullopt;
    }
    return Found->second;
}

[[nodiscard]] bool ReadVec3(const nlohmann::json& Value, core::Vec3& Out) {
    if (!Value.is_array() || Value.size() != 3u) {
        return false;
    }
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        const nlohmann::json& Component = Value[static_cast<usize>(Axis)];
        if (!Component.is_number()) {
            return false;
        }
        Out[Axis] = Component.get<f32>();
        if (!std::isfinite(Out[Axis])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool BuildUnchecked(
    const nlohmann::json& Mmd,
    const std::unordered_map<usize, u32>& NodeToJoint,
    asset::MmdRigData& OutRig,
    std::string& OutError
) {
    asset::MmdRigData Rig{};

    // Deform order: after-physics bones last, then by deform layer, then by PMX index (stable).
    struct OrderKey {
        bool AfterPhysics = false;
        i64 Layer = 0;
        usize Index = 0;
        u32 Joint = 0;
    };
    std::vector<OrderKey> Order;
    const nlohmann::json Bones = Mmd.value("bones", nlohmann::json::array());
    for (usize Index = 0; Index < Bones.size(); ++Index) {
        const nlohmann::json& Bone = Bones[Index];
        const std::optional<u32> Joint = Bone.is_object() ? JointOfNode(Bone, "node", NodeToJoint) : std::nullopt;
        if (!Joint) {
            continue;
        }
        Order.push_back(
            OrderKey{
                .AfterPhysics = Bone.value("after_physics", false),
                .Layer = Bone.value("layer", i64{0}),
                .Index = Index,
                .Joint = *Joint,
            }
        );
    }
    std::ranges::sort(Order, [](const OrderKey& Lhs, const OrderKey& Rhs) {
        return std::tie(Lhs.AfterPhysics, Lhs.Layer, Lhs.Index) < std::tie(Rhs.AfterPhysics, Rhs.Layer, Rhs.Index);
    });
    Rig.EvaluationOrder.reserve(Order.size());
    for (const OrderKey& Key : Order) {
        Rig.EvaluationOrder.push_back(Key.Joint);
    }

    for (const nlohmann::json& Entry : Mmd.value("ik", nlohmann::json::array())) {
        if (!Entry.is_object()) {
            continue;
        }
        const std::optional<u32> IkJoint = JointOfNode(Entry, "node", NodeToJoint);
        const std::optional<u32> Effector = JointOfNode(Entry, "target", NodeToJoint);
        if (!IkJoint || !Effector) {
            continue;
        }
        asset::MmdIkChainDescription Chain{};
        Chain.IkJoint = *IkJoint;
        Chain.EffectorJoint = *Effector;
        Chain.LoopCount = std::clamp(Entry.value("loop_count", 40u), 1u, 1024u);
        Chain.LimitAngle = Entry.value("limit_angle", 2.0f);
        if (!std::isfinite(Chain.LimitAngle) || Chain.LimitAngle <= 0.0f) {
            Chain.LimitAngle = 2.0f;
        }
        bool LinksComplete = true;
        for (const nlohmann::json& LinkEntry : Entry.value("links", nlohmann::json::array())) {
            const std::optional<u32> LinkJoint =
                LinkEntry.is_object() ? JointOfNode(LinkEntry, "node", NodeToJoint) : std::nullopt;
            if (!LinkJoint) {
                LinksComplete = false;
                break;
            }
            asset::MmdIkLinkDescription Link{.Joint = *LinkJoint};
            if (LinkEntry.contains("limit_min") && LinkEntry.contains("limit_max")) {
                if (!ReadVec3(LinkEntry["limit_min"], Link.LimitMin) ||
                    !ReadVec3(LinkEntry["limit_max"], Link.LimitMax)) {
                    OutError = "extras.mmd IK link limit is not a finite [x, y, z]";
                    return false;
                }
                Link.HasLimit = true;
            }
            Chain.Links.push_back(Link);
        }
        if (LinksComplete && !Chain.Links.empty()) {
            Rig.IkChains.push_back(std::move(Chain));
        }
    }

    for (const nlohmann::json& Entry : Mmd.value("append", nlohmann::json::array())) {
        if (!Entry.is_object()) {
            continue;
        }
        const std::optional<u32> Joint = JointOfNode(Entry, "node", NodeToJoint);
        const std::optional<u32> Source = JointOfNode(Entry, "source", NodeToJoint);
        if (!Joint || !Source || *Joint == *Source) {
            continue;
        }
        asset::MmdAppendDescription Append{
            .Joint = *Joint,
            .Source = *Source,
            .Ratio = Entry.value("ratio", 1.0f),
            .Rotation = Entry.value("rotation", false),
            .Translation = Entry.value("translation", false),
            .Local = Entry.value("local", false),
        };
        if (!std::isfinite(Append.Ratio)) {
            OutError = "extras.mmd append ratio is not finite";
            return false;
        }
        if (Append.Rotation || Append.Translation) {
            Rig.Appends.push_back(Append);
        }
    }

    OutRig = std::move(Rig);
    return true;
}

}  // namespace

bool BuildMmdRigFromGltfExtras(
    const nlohmann::json& GltfJson,
    const std::unordered_map<usize, u32>& NodeToJoint,
    asset::MmdRigData& OutRig,
    std::string& OutError
) {
    OutRig = asset::MmdRigData{};
    if (!GltfJson.is_object()) {
        return true;
    }
    const auto Extras = GltfJson.find("extras");
    if (Extras == GltfJson.end() || !Extras->is_object()) {
        return true;
    }
    const auto Mmd = Extras->find("mmd");
    if (Mmd == Extras->end() || !Mmd->is_object()) {
        return true;
    }
    try {
        return BuildUnchecked(*Mmd, NodeToJoint, OutRig, OutError);
    } catch (const nlohmann::json::exception& Ex) {
        OutRig = asset::MmdRigData{};
        OutError = std::string("extras.mmd: ") + Ex.what();
        return false;
    }
}

}  // namespace plana::cooker
