#include "plana/asset/MmdRig.h"

#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/JsonRead.h"

namespace plana::asset {

namespace {

constexpr u32 MmdRigVersion = 1;
constexpr u32 MaxIkLoops = 1024;

[[nodiscard]] nlohmann::json Vec3ToJson(const core::Vec3& Value) {
    return nlohmann::json::array({Value.x, Value.y, Value.z});
}

// Reads Key as a joint index below JointCount; records an error on the reader otherwise.
void ReadJoint(core::JsonObjectReader& Reader, std::string_view Key, u32 JointCount, u32& Out) {
    u32 Joint = JointCount;
    Reader.ReadRequired(Key, Joint);
    if (!Reader.HasError() && Joint >= JointCount) {
        Reader.Fail(Key, "joint index out of range");
    }
    Out = Joint;
}

[[nodiscard]] const nlohmann::json& ArrayOrEmpty(core::JsonObjectReader& Reader, std::string_view Key) {
    static const nlohmann::json Empty = nlohmann::json::array();
    const nlohmann::json* Value = Reader.Find(Key);
    if (Value == nullptr) {
        return Empty;
    }
    if (!Value->is_array()) {
        Reader.Fail(Key, "must be an array");
        return Empty;
    }
    return *Value;
}

[[nodiscard]] bool ParseIkChain(
    const nlohmann::json& Entry,
    const std::string& Path,
    u32 JointCount,
    MmdIkChainDescription& Out,
    std::string& OutError
) {
    core::JsonObjectReader Reader(Entry, Path);
    MmdIkChainDescription Chain{};
    ReadJoint(Reader, "joint", JointCount, Chain.IkJoint);
    ReadJoint(Reader, "effector", JointCount, Chain.EffectorJoint);
    Reader.Read("loops", Chain.LoopCount);
    Reader.Read("limit_angle", Chain.LimitAngle);
    if (Chain.LoopCount == 0u || Chain.LoopCount > MaxIkLoops) {
        Reader.Fail("loops", "must be from 1 to 1024");
    }
    if (Chain.LimitAngle <= 0.0f) {
        Reader.Fail("limit_angle", "must be > 0");
    }
    const nlohmann::json& Links = ArrayOrEmpty(Reader, "links");
    if (!Reader.Finish(OutError)) {
        return false;
    }
    usize LinkIndex = 0;
    for (const nlohmann::json& LinkJson : Links) {
        core::JsonObjectReader LinkReader(LinkJson, std::format("{}.links[{}]", Path, LinkIndex++));
        MmdIkLinkDescription Link{};
        ReadJoint(LinkReader, "joint", JointCount, Link.Joint);
        const bool HasMin = core::JsonFind(LinkJson, "min") != nullptr;
        const bool HasMax = core::JsonFind(LinkJson, "max") != nullptr;
        if (HasMin != HasMax) {
            LinkReader.Fail("min", "min and max come together");
        }
        Link.HasLimit = HasMin && HasMax;
        LinkReader.Read("min", Link.LimitMin);
        LinkReader.Read("max", Link.LimitMax);
        if (!LinkReader.Finish(OutError)) {
            return false;
        }
        Chain.Links.push_back(Link);
    }
    if (Chain.Links.empty()) {
        OutError = std::format("{}: IK chain without links", Path);
        return false;
    }
    Out = std::move(Chain);
    return true;
}

[[nodiscard]] bool ParseAppend(
    const nlohmann::json& Entry,
    const std::string& Path,
    u32 JointCount,
    MmdAppendDescription& Out,
    std::string& OutError
) {
    core::JsonObjectReader Reader(Entry, Path);
    MmdAppendDescription Append{};
    ReadJoint(Reader, "joint", JointCount, Append.Joint);
    ReadJoint(Reader, "source", JointCount, Append.Source);
    if (!Reader.HasError() && Append.Joint == Append.Source) {
        Reader.Fail("source", "must differ from joint");
    }
    Reader.Read("ratio", Append.Ratio);
    Reader.Read("rotation", Append.Rotation);
    Reader.Read("translation", Append.Translation);
    Reader.Read("local", Append.Local);
    if (!Reader.Finish(OutError)) {
        return false;
    }
    Out = Append;
    return true;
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
    core::JsonObjectReader Reader(Root, "MMD rig");
    u32 Version = 0;
    Reader.ReadRequired("version", Version);
    if (!Reader.HasError() && Version != MmdRigVersion) {
        Reader.Fail("version", "must be 1");
    }
    MmdRigData Rig{};
    const nlohmann::json* Order = Reader.Find("order");
    if (Order == nullptr || !Order->is_array()) {
        Reader.Fail("order", "must be an array of joint indices");
    } else {
        for (const nlohmann::json& Joint : *Order) {
            const std::optional<u32> JointIndex = core::JsonAsU32(Joint);
            if (!JointIndex || *JointIndex >= JointCount) {
                Reader.Fail("order", "joint index out of range");
                break;
            }
            Rig.EvaluationOrder.push_back(*JointIndex);
        }
    }
    const nlohmann::json& Chains = ArrayOrEmpty(Reader, "ik");
    const nlohmann::json& Appends = ArrayOrEmpty(Reader, "append");
    if (!Reader.Finish(OutError)) {
        return false;
    }
    usize ChainIndex = 0;
    for (const nlohmann::json& ChainJson : Chains) {
        MmdIkChainDescription Chain{};
        if (!ParseIkChain(ChainJson, std::format("MMD rig.ik[{}]", ChainIndex++), JointCount, Chain, OutError)) {
            return false;
        }
        Rig.IkChains.push_back(std::move(Chain));
    }
    usize AppendIndex = 0;
    for (const nlohmann::json& AppendJson : Appends) {
        MmdAppendDescription Append{};
        if (!ParseAppend(AppendJson, std::format("MMD rig.append[{}]", AppendIndex++), JointCount, Append, OutError)) {
            return false;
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
