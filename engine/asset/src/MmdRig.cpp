#include "plana/asset/MmdRig.h"

#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

namespace plana::asset {

namespace {

constexpr u32 MmdRigVersion = 1;
constexpr u32 MaxIkLoops = 1024;

[[nodiscard]] nlohmann::json Vec3ToJson(const core::Vec3& Value) {
    return nlohmann::json::array({Value.x, Value.y, Value.z});
}

[[nodiscard]] bool ReadVec3(const nlohmann::json& Value, core::Vec3& Out) {
    if (!Value.is_array() || Value.size() != 3u) {
        return false;
    }
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        const nlohmann::json& Component = Value[static_cast<usize>(Axis)];
        if (!Component.is_number() || !std::isfinite(Component.get<f32>())) {
            return false;
        }
        Out[Axis] = Component.get<f32>();
    }
    return true;
}

[[nodiscard]] bool ReadJoint(const nlohmann::json& Object, const char* Key, u32 JointCount, u32& Out) {
    const auto It = Object.find(Key);
    if (It == Object.end() || !It->is_number_unsigned()) {
        return false;
    }
    Out = It->get<u32>();
    return Out < JointCount;
}

}  // namespace

std::string SerializeMmdRigJson(const MmdRigData& Rig) {
    nlohmann::json Root = nlohmann::json::object();
    Root["version"] = MmdRigVersion;
    Root["order"] = Rig.EvaluationOrder;
    nlohmann::json Chains = nlohmann::json::array();
    for (const MmdIkChainDescription& Chain : Rig.IkChains) {
        nlohmann::json Links = nlohmann::json::array();
        for (const MmdIkLinkDescription& Link : Chain.Links) {
            nlohmann::json Entry = {{"joint", Link.Joint}};
            if (Link.HasLimit) {
                Entry["min"] = Vec3ToJson(Link.LimitMin);
                Entry["max"] = Vec3ToJson(Link.LimitMax);
            }
            Links.push_back(std::move(Entry));
        }
        Chains.push_back({
            {"joint", Chain.IkJoint},
            {"effector", Chain.EffectorJoint},
            {"loops", Chain.LoopCount},
            {"limit_angle", Chain.LimitAngle},
            {"links", std::move(Links)},
        });
    }
    Root["ik"] = std::move(Chains);
    nlohmann::json Appends = nlohmann::json::array();
    for (const MmdAppendDescription& Append : Rig.Appends) {
        Appends.push_back({
            {"joint", Append.Joint},
            {"source", Append.Source},
            {"ratio", Append.Ratio},
            {"rotation", Append.Rotation},
            {"translation", Append.Translation},
            {"local", Append.Local},
        });
    }
    Root["append"] = std::move(Appends);
    return core::ToCanonicalJsonText(Root);
}

namespace {

[[nodiscard]] bool ParseMmdRigJsonUnchecked(
    std::string_view Text,
    u32 JointCount,
    MmdRigData& Out,
    std::string& OutError
) {
    const nlohmann::json Root = nlohmann::json::parse(Text, nullptr, false);
    if (!Root.is_object() || Root.value("version", 0u) != MmdRigVersion) {
        OutError = "MMD rig: not a version 1 JSON object";
        return false;
    }
    MmdRigData Rig{};
    const auto Fail = [&](const char* Message) {
        OutError = std::string("MMD rig: ") + Message;
        return false;
    };
    const auto OrderIt = Root.find("order");
    if (OrderIt == Root.end() || !OrderIt->is_array()) {
        return Fail("missing order");
    }
    for (const nlohmann::json& Joint : *OrderIt) {
        if (!Joint.is_number_unsigned() || Joint.get<u32>() >= JointCount) {
            return Fail("order joint out of range");
        }
        Rig.EvaluationOrder.push_back(Joint.get<u32>());
    }
    for (const nlohmann::json& Entry : Root.value("ik", nlohmann::json::array())) {
        MmdIkChainDescription Chain{};
        if (!Entry.is_object() || !ReadJoint(Entry, "joint", JointCount, Chain.IkJoint) ||
            !ReadJoint(Entry, "effector", JointCount, Chain.EffectorJoint)) {
            return Fail("IK chain joint out of range");
        }
        Chain.LoopCount = Entry.value("loops", 40u);
        Chain.LimitAngle = Entry.value("limit_angle", 2.0f);
        if (Chain.LoopCount == 0u || Chain.LoopCount > MaxIkLoops || !std::isfinite(Chain.LimitAngle) ||
            Chain.LimitAngle <= 0.0f) {
            return Fail("IK chain loop count or limit angle out of range");
        }
        for (const nlohmann::json& LinkEntry : Entry.value("links", nlohmann::json::array())) {
            MmdIkLinkDescription Link{};
            if (!LinkEntry.is_object() || !ReadJoint(LinkEntry, "joint", JointCount, Link.Joint)) {
                return Fail("IK link joint out of range");
            }
            if (LinkEntry.contains("min") || LinkEntry.contains("max")) {
                Link.HasLimit = true;
                if (!ReadVec3(LinkEntry.value("min", nlohmann::json{}), Link.LimitMin) ||
                    !ReadVec3(LinkEntry.value("max", nlohmann::json{}), Link.LimitMax)) {
                    return Fail("IK link limit is not a finite [x, y, z]");
                }
            }
            Chain.Links.push_back(Link);
        }
        if (Chain.Links.empty()) {
            return Fail("IK chain without links");
        }
        Rig.IkChains.push_back(std::move(Chain));
    }
    for (const nlohmann::json& Entry : Root.value("append", nlohmann::json::array())) {
        MmdAppendDescription Append{};
        if (!Entry.is_object() || !ReadJoint(Entry, "joint", JointCount, Append.Joint) ||
            !ReadJoint(Entry, "source", JointCount, Append.Source) || Append.Joint == Append.Source) {
            return Fail("append joint out of range");
        }
        Append.Ratio = Entry.value("ratio", 1.0f);
        Append.Rotation = Entry.value("rotation", false);
        Append.Translation = Entry.value("translation", false);
        Append.Local = Entry.value("local", false);
        if (!std::isfinite(Append.Ratio)) {
            return Fail("append ratio is not finite");
        }
        Rig.Appends.push_back(Append);
    }
    Out = std::move(Rig);
    return true;
}

}  // namespace

bool ParseMmdRigJson(std::string_view Text, u32 JointCount, MmdRigData& Out, std::string& OutError) {
    Out = MmdRigData{};
    try {
        return ParseMmdRigJsonUnchecked(Text, JointCount, Out, OutError);
    } catch (const nlohmann::json::exception& Ex) {
        Out = MmdRigData{};
        OutError = std::string("MMD rig: ") + Ex.what();
        return false;
    }
}

}  // namespace plana::asset
