#include "plana/asset/MmdRig.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::asset {

namespace {

constexpr u32 MmdRigVersion = 1;
constexpr u32 MaxIkLoops = 1024;

[[nodiscard]] core::Json Vec3ToJson(const core::Vec3& Value) {
    return core::Json::MakeArray({Value.x, Value.y, Value.z});
}

void ReadJoint(core::JsonObjectReader& Reader, std::string_view Key, u32 JointCount, u32& Out) {
    u32 Joint = JointCount;
    Reader.ReadRequired(Key, Joint);
    if (!Reader.HasError() && Joint >= JointCount) {
        Reader.Fail(Key, "joint index out of range");
    }
    Out = Joint;
}

void ReadIkLink(core::JsonObjectReader& Reader, u32 JointCount, MmdIkLinkDescription& Out) {
    ReadJoint(Reader, "Joint", JointCount, Out.Joint);
    const bool HasMin = Reader.Has("Min");
    const bool HasMax = Reader.Has("Max");
    if (HasMin != HasMax) {
        Reader.Fail("Min", "min and max come together");
    }
    Out.HasLimit = HasMin && HasMax;
    Reader.Read("Min", Out.LimitMin);
    Reader.Read("Max", Out.LimitMax);
}

void ReadIkChain(core::JsonObjectReader& Reader, u32 JointCount, MmdIkChainDescription& Out) {
    ReadJoint(Reader, "Joint", JointCount, Out.IkJoint);
    ReadJoint(Reader, "Effector", JointCount, Out.EffectorJoint);
    Reader.Read("Loops", Out.LoopCount);
    Reader.Read("LimitAngle", Out.LimitAngle);
    if (Out.LoopCount == 0u || Out.LoopCount > MaxIkLoops) {
        Reader.Fail("Loops", "must be from 1 to 1024");
    }
    if (Out.LimitAngle <= 0.0f) {
        Reader.Fail("LimitAngle", "must be > 0");
    }
    Reader.ReadArray("Links", Out.Links, [JointCount](core::JsonObjectReader& Link, MmdIkLinkDescription& Parsed) {
        ReadIkLink(Link, JointCount, Parsed);
    });
    if (!Reader.HasError() && Out.Links.empty()) {
        Reader.Fail("Links", "IK chain without links");
    }
}

void ReadAppend(core::JsonObjectReader& Reader, u32 JointCount, MmdAppendDescription& Out) {
    ReadJoint(Reader, "Joint", JointCount, Out.Joint);
    ReadJoint(Reader, "Source", JointCount, Out.Source);
    if (!Reader.HasError() && Out.Joint == Out.Source) {
        Reader.Fail("Source", "must differ from joint");
    }
    Reader.Read("Ratio", Out.Ratio);
    Reader.Read("Rotation", Out.Rotation);
    Reader.Read("Translation", Out.Translation);
    Reader.Read("Local", Out.Local);
}

}  // namespace

std::string MmdRigToJsonText(const MmdRigData& Rig) {
    core::Json Root = core::Json::MakeObject();
    Root["Version"] = MmdRigVersion;
    Root["Order"] = Rig.EvaluationOrder;
    core::Json Chains = core::Json::MakeArray();
    for (const MmdIkChainDescription& Chain : Rig.IkChains) {
        core::Json Links = core::Json::MakeArray();
        for (const MmdIkLinkDescription& Link : Chain.Links) {
            core::Json Entry = {{"Joint", Link.Joint}};
            if (Link.HasLimit) {
                Entry["Min"] = Vec3ToJson(Link.LimitMin);
                Entry["Max"] = Vec3ToJson(Link.LimitMax);
            }
            Links.PushBack(std::move(Entry));
        }
        Chains.PushBack({
            {"Joint", Chain.IkJoint},
            {"Effector", Chain.EffectorJoint},
            {"Loops", Chain.LoopCount},
            {"LimitAngle", Chain.LimitAngle},
            {"Links", std::move(Links)},
        });
    }
    Root["Ik"] = std::move(Chains);
    core::Json Appends = core::Json::MakeArray();
    for (const MmdAppendDescription& Append : Rig.Appends) {
        Appends.PushBack({
            {"Joint", Append.Joint},
            {"Source", Append.Source},
            {"Ratio", Append.Ratio},
            {"Rotation", Append.Rotation},
            {"Translation", Append.Translation},
            {"Local", Append.Local},
        });
    }
    Root["Append"] = std::move(Appends);
    return core::ToCanonicalJsonText(Root);
}

core::Result<MmdRigData> MmdRigFromJsonText(std::string_view Text, u32 JointCount) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(Root.error().WithContext("MMD rig"));
    }
    core::JsonObjectReader Reader(*Root, "MMD rig");
    u32 Version = 0;
    Reader.ReadRequired("Version", Version);
    if (!Reader.HasError() && Version != MmdRigVersion) {
        Reader.Fail("Version", "must be 1");
    }
    MmdRigData Rig{};
    Reader.ReadRequired("Order", Rig.EvaluationOrder);
    const auto OutOfRange = [JointCount](u32 Joint) {
        return Joint >= JointCount;
    };
    if (!Reader.HasError() && std::ranges::any_of(Rig.EvaluationOrder, OutOfRange)) {
        Reader.Fail("Order", "joint index out of range");
    }
    Reader.ReadArray("Ik", Rig.IkChains, [JointCount](core::JsonObjectReader& Chain, MmdIkChainDescription& Parsed) {
        ReadIkChain(Chain, JointCount, Parsed);
    });
    Reader.ReadArray("Append", Rig.Appends, [JointCount](core::JsonObjectReader& Append, MmdAppendDescription& Parsed) {
        ReadAppend(Append, JointCount, Parsed);
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Rig;
}

}  // namespace plana::asset
