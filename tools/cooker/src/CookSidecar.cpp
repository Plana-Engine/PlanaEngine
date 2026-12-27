#include "plana/cooker/CookSidecar.h"

#include <algorithm>
#include <string>
#include <utility>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Types.h"

namespace plana::cooker {

namespace {

void ReadCookSidecarRule(core::JsonObjectReader& Reader, CookSidecarMaterialRule& Rule) {
    Reader.Read("Name", Rule.Name);
    Reader.Read("Match", Rule.Match);
    if (Rule.Name.has_value() && Reader.Has("Match")) {
        Reader.Fail("Match", "cannot be used together with name");
    }
    for (const SidecarTexture& Texture : SidecarTextures) {
        std::string File;
        Reader.Read(asset::GetMaterialTextureSlotName(Texture.Slot), File);
        if (!File.empty()) {
            Rule.TextureFiles.emplace(Texture.Slot, std::move(File));
        }
    }
    Reader.ReadObject("FaceShade", [&Rule](core::JsonObjectReader& Heights) {
        FaceShadeLandmarks& Landmarks = Rule.FaceShade.emplace();
        Heights.Read("EyeHeightM", Landmarks.EyeHeightM);
        Heights.Read("NoseTipHeightM", Landmarks.NoseTipHeightM);
        Heights.Read("MouthHeightM", Landmarks.MouthHeightM);
        Heights.Read("ChinHeightM", Landmarks.ChinHeightM);
    });
    if (Rule.FaceShade && Rule.TextureFiles.contains(asset::MaterialTextureSlot::FaceSdf)) {
        Reader.Fail("FaceShade", "cannot be used together with FaceSdf");
    }
    Reader.Read("HairShadeLocks", Rule.HairShadeLocks);
    if (Rule.HairShadeLocks && Rule.TextureFiles.contains(asset::MaterialTextureSlot::ToonControl)) {
        Reader.Fail("HairShadeLocks", "cannot be used together with ToonControl");
    }
    for (const std::string& Key : Reader.Keys()) {
        if (asset::IsMaterialRuleField(Key)) {
            Reader.Read(Key, Rule.LookFields[Key]);
        }
    }
}

void ReadHumanoidBones(core::JsonObjectReader& Reader, std::vector<HumanoidBoneOverride>& Out) {
    for (const std::string& Key : Reader.Keys()) {
        HumanoidBoneOverride Override{.Bone = asset::ParseHumanoidBoneId(Key)};
        if (Override.Bone == asset::HumanoidBoneId::Invalid) {
            Reader.Fail(Key, "is not a humanoid bone name (VRM 1.0, such as leftUpperArm)");
            return;
        }
        Reader.Read(Key, Override.JointName);
        if (std::ranges::contains(Out, Override.Bone, &HumanoidBoneOverride::Bone)) {
            Reader.Fail(Key, "names a bone given twice");
        }
        if (!Override.JointName.empty() &&
            std::ranges::contains(Out, Override.JointName, &HumanoidBoneOverride::JointName)) {
            Reader.Fail(Key, "uses the joint of another bone");
        }
        Out.push_back(std::move(Override));
    }
}

}  // namespace

core::Result<CookSidecar> ParseCookSidecar(std::string_view Text) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(Root.error().WithContext("not valid JSON"));
    }
    core::JsonObjectReader Reader(*Root, "cook sidecar");
    CookSidecar Parsed;
    Reader.Read("OutlineNormals", Parsed.OutlineNormals);
    // Table sizes convert_pmx_to_gltf.py writes for people; the cooker reads the rig from the glTF itself.
    Reader.Skip("Mmd");
    Reader.ReadArray(
        "Materials",
        Parsed.Materials,
        [](core::JsonObjectReader& RuleReader, CookSidecarMaterialRule& Rule) {
            ReadCookSidecarRule(RuleReader, Rule);
        }
    );
    Reader.ReadObject("HumanoidBones", [&Parsed](core::JsonObjectReader& Bones) {
        ReadHumanoidBones(Bones, Parsed.HumanoidBones);
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    asset::MaterialBinaryDescription Scratch{};
    for (usize Index = 0; Index < Parsed.Materials.size(); ++Index) {
        core::Result<asset::MaterialBinaryDescription> Checked = asset::ApplyMaterialRuleFields(
            Parsed.Materials[Index].LookFields,
            Scratch,
            Reader.ElementPath("Materials", Index)
        );
        if (!Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    return Parsed;
}

core::Result<ImageCookSidecar> ParseImageCookSidecar(std::string_view Text) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(Root.error().WithContext("not valid JSON"));
    }
    core::JsonObjectReader Reader(*Root, "image cook sidecar");
    ImageCookSidecar Parsed;
    Reader.Read("UnrelatedChannels", Parsed.UnrelatedChannels);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

}  // namespace plana::cooker
