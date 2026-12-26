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
    Reader.Read("name", Rule.Name);
    Reader.Read("match", Rule.Match);
    if (Rule.Name.has_value() && Reader.Has("match")) {
        Reader.Fail("match", "cannot be used together with name");
    }
    for (const SidecarTexture& Texture : SidecarTextures) {
        std::string File;
        Reader.Read(asset::GetMaterialTextureSlotName(Texture.Slot), File);
        if (!File.empty()) {
            Rule.TextureFiles.emplace(Texture.Slot, std::move(File));
        }
    }
    Reader.ReadObject("face_shade", [&Rule](core::JsonObjectReader& Heights) {
        FaceShadeLandmarks& Landmarks = Rule.FaceShade.emplace();
        Heights.Read("eye_height_m", Landmarks.EyeHeightM);
        Heights.Read("nose_tip_height_m", Landmarks.NoseTipHeightM);
        Heights.Read("mouth_height_m", Landmarks.MouthHeightM);
        Heights.Read("chin_height_m", Landmarks.ChinHeightM);
    });
    if (Rule.FaceShade && Rule.TextureFiles.contains(asset::MaterialTextureSlot::FaceSdf)) {
        Reader.Fail("face_shade", "cannot be used together with face_sdf");
    }
    Reader.Read("hair_shade_locks", Rule.HairShadeLocks);
    if (Rule.HairShadeLocks && Rule.TextureFiles.contains(asset::MaterialTextureSlot::ToonControl)) {
        Reader.Fail("hair_shade_locks", "cannot be used together with toon_control");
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
    Reader.Read("outline_normals", Parsed.OutlineNormals);
    // Table sizes convert_pmx_to_gltf.py writes for people; the cooker reads the rig from the glTF itself.
    Reader.Skip("mmd");
    Reader.ReadArray(
        "materials",
        Parsed.Materials,
        [](core::JsonObjectReader& RuleReader, CookSidecarMaterialRule& Rule) {
            ReadCookSidecarRule(RuleReader, Rule);
        }
    );
    Reader.ReadObject("humanoid_bones", [&Parsed](core::JsonObjectReader& Bones) {
        ReadHumanoidBones(Bones, Parsed.HumanoidBones);
    });
    Reader.Read("arm_spread_deg", Parsed.ArmSpreadDeg);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    asset::MaterialBinaryDescription Scratch{};
    for (usize Index = 0; Index < Parsed.Materials.size(); ++Index) {
        core::Result<asset::MaterialBinaryDescription> Checked = asset::ApplyMaterialRuleFields(
            Parsed.Materials[Index].LookFields,
            Scratch,
            Reader.ElementPath("materials", Index)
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
    Reader.Read("unrelated_channels", Parsed.UnrelatedChannels);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

}  // namespace plana::cooker
