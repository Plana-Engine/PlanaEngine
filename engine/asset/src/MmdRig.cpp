#include "plana/asset/MmdRig.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"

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

void ReadIkLink(core::JsonObjectReader& Reader, u32 JointCount, MmdIkLinkDescription& Out) {
    ReadJoint(Reader, "joint", JointCount, Out.Joint);
    const bool HasMin = Reader.Has("min");
    const bool HasMax = Reader.Has("max");
    if (HasMin != HasMax) {
        Reader.Fail("min", "min and max come together");
    }
    Out.HasLimit = HasMin && HasMax;
    Reader.Read("min", Out.LimitMin);
    Reader.Read("max", Out.LimitMax);
}

void ReadIkChain(core::JsonObjectReader& Reader, u32 JointCount, MmdIkChainDescription& Out) {
    ReadJoint(Reader, "joint", JointCount, Out.IkJoint);
    ReadJoint(Reader, "effector", JointCount, Out.EffectorJoint);
    Reader.Read("loops", Out.LoopCount);
    Reader.Read("limit_angle", Out.LimitAngle);
    if (Out.LoopCount == 0u || Out.LoopCount > MaxIkLoops) {
        Reader.Fail("loops", "must be from 1 to 1024");
    }
    if (Out.LimitAngle <= 0.0f) {
        Reader.Fail("limit_angle", "must be > 0");
    }
    Reader.ReadArray("links", Out.Links, [JointCount](core::JsonObjectReader& Link, MmdIkLinkDescription& Parsed) {
        ReadIkLink(Link, JointCount, Parsed);
    });
    if (!Reader.HasError() && Out.Links.empty()) {
        Reader.Fail("links", "IK chain without links");
    }
}

void ReadAppend(core::JsonObjectReader& Reader, u32 JointCount, MmdAppendDescription& Out) {
    ReadJoint(Reader, "joint", JointCount, Out.Joint);
    ReadJoint(Reader, "source", JointCount, Out.Source);
    if (!Reader.HasError() && Out.Joint == Out.Source) {
        Reader.Fail("source", "must differ from joint");
    }
    Reader.Read("ratio", Out.Ratio);
    Reader.Read("rotation", Out.Rotation);
    Reader.Read("translation", Out.Translation);
    Reader.Read("local", Out.Local);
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

bool ParseMmdRigJson(std::string_view Text, u32 JointCount, MmdRigData& Out, std::string& OutError) {
    Out = MmdRigData{};
    const nlohmann::json Root = nlohmann::json::parse(Text, nullptr, false);
    core::JsonObjectReader Reader(Root, "MMD rig");
    u32 Version = 0;
    Reader.ReadRequired("version", Version);
    if (!Reader.HasError() && Version != MmdRigVersion) {
        Reader.Fail("version", "must be 1");
    }
    MmdRigData Rig{};
    Reader.ReadRequired("order", Rig.EvaluationOrder);
    const auto OutOfRange = [JointCount](u32 Joint) {
        return Joint >= JointCount;
    };
    if (!Reader.HasError() && std::ranges::any_of(Rig.EvaluationOrder, OutOfRange)) {
        Reader.Fail("order", "joint index out of range");
    }
    Reader.ReadArray("ik", Rig.IkChains, [JointCount](core::JsonObjectReader& Chain, MmdIkChainDescription& Parsed) {
        ReadIkChain(Chain, JointCount, Parsed);
    });
    Reader.ReadArray("append", Rig.Appends, [JointCount](core::JsonObjectReader& Append, MmdAppendDescription& Parsed) {
        ReadAppend(Append, JointCount, Parsed);
    });
    if (!Reader.Finish(OutError)) {
        return false;
    }
    Out = std::move(Rig);
    return true;
}

}  // namespace plana::asset
