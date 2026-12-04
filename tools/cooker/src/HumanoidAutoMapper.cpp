#include "plana/cooker/HumanoidAutoMapper.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <nlohmann/json.hpp>

#include "plana/core/JsonRead.h"

namespace plana::cooker {

namespace {

std::string LowerAlnum(std::string_view String) {
    std::string Out;
    Out.reserve(String.size());
    for (const char Ch : String) {
        if (std::isalnum(static_cast<unsigned char>(Ch)) != 0) {
            Out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(Ch))));
        }
    }
    return Out;
}

asset::ExpressionPresetId MatchCommonMorphNameToPreset(std::string_view MorphName) {
    const std::string Clean = LowerAlnum(MorphName);
    const asset::ExpressionPresetId Direct = asset::ParseExpressionPresetId(Clean);
    if (Direct != asset::ExpressionPresetId::Invalid) {
        return Direct;
    }
    const auto HasSubstr = [](std::string_view Haystack, std::string_view Needle) noexcept {
        return Haystack.find(Needle) != std::string_view::npos;
    };
    if (HasSubstr(Clean, "blink") && !HasSubstr(Clean, "left") && !HasSubstr(Clean, "right")) {
        return asset::ExpressionPresetId::Blink;
    }
    if (Clean == "eyeblinkleft" || Clean == "blinkl" || Clean == "winkleft") {
        return asset::ExpressionPresetId::BlinkLeft;
    }
    if (Clean == "eyeblinkright" || Clean == "blinkr" || Clean == "winkright") {
        return asset::ExpressionPresetId::BlinkRight;
    }
    if (HasSubstr(Clean, "smile") || HasSubstr(Clean, "happy") || HasSubstr(Clean, "joy")) {
        return asset::ExpressionPresetId::Happy;
    }
    if (HasSubstr(Clean, "angry") || HasSubstr(Clean, "browdown")) {
        return asset::ExpressionPresetId::Angry;
    }
    if (HasSubstr(Clean, "sad") || HasSubstr(Clean, "frown") || HasSubstr(Clean, "sorrow")) {
        return asset::ExpressionPresetId::Sad;
    }
    if (HasSubstr(Clean, "surprise") || HasSubstr(Clean, "wide")) {
        return asset::ExpressionPresetId::Surprised;
    }
    if (Clean == "jawopen" || Clean == "vrcva" || Clean == "visemeaa" || Clean == "mouthopen") {
        return asset::ExpressionPresetId::Aa;
    }
    if (Clean == "vrcvih" || Clean == "visemeih") {
        return asset::ExpressionPresetId::Ih;
    }
    if (Clean == "vrcvou" || Clean == "visemeou") {
        return asset::ExpressionPresetId::Ou;
    }
    if (Clean == "vrcvee" || Clean == "visemeee") {
        return asset::ExpressionPresetId::Ee;
    }
    if (Clean == "vrcvoh" || Clean == "visemeoh") {
        return asset::ExpressionPresetId::Oh;
    }
    return asset::ExpressionPresetId::Invalid;
}

}  // namespace

bool ExtractRawGltfJsonFromFile(const std::filesystem::path& FilePath, nlohmann::json& OutJson) {
    OutJson = nlohmann::json::object();
    std::ifstream In(FilePath, std::ios::binary | std::ios::ate);
    if (!In.is_open()) {
        return false;
    }
    const std::streamsize FileLength = In.tellg();
    if (FileLength <= 0) {
        return false;
    }
    In.seekg(0, std::ios::beg);

    if (FileLength >= 20) {
        std::array<u32, 5> GlbHdr{};
        In.read(reinterpret_cast<char*>(GlbHdr.data()), sizeof(GlbHdr));
        if (In.good() && GlbHdr[0] == 0x46546C67u && GlbHdr[1] == 2u && GlbHdr[4] == 0x4E4F534Au) {
            const u32 JsonChunkBytes = GlbHdr[3];
            if (static_cast<u64>(JsonChunkBytes) + 20u <= static_cast<u64>(FileLength)) {
                std::string JsonString(JsonChunkBytes, '\0');
                In.read(JsonString.data(), static_cast<std::streamsize>(JsonChunkBytes));
                if (!In) {
                    return false;
                }
                OutJson = nlohmann::json::parse(JsonString, nullptr, false, true);
                return OutJson.is_object();
            }
            return false;
        }
        In.seekg(0, std::ios::beg);
    }

    std::string Text(static_cast<usize>(FileLength), '\0');
    In.read(Text.data(), FileLength);
    if (!In) {
        return false;
    }
    OutJson = nlohmann::json::parse(Text, nullptr, false, true);
    return OutJson.is_object();
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
VrmExtractedMetadata ExtractVrmAndMorphMetadata(const nlohmann::json& RawGltfJson) {
    VrmExtractedMetadata Meta{};
    if (!RawGltfJson.is_object()) {
        return Meta;
    }

    // 1. Extract per-mesh morph target names & default weights from glTF meshes[].
    if (RawGltfJson.contains("meshes") && RawGltfJson["meshes"].is_array()) {
        const auto& MeshesArray = RawGltfJson["meshes"];
        Meta.MeshMorphTargetNames.resize(MeshesArray.size());
        Meta.MeshDefaultMorphWeights.resize(MeshesArray.size());

        for (usize MeshIndex = 0; MeshIndex < MeshesArray.size(); ++MeshIndex) {
            const auto& MeshJson = MeshesArray[MeshIndex];
            if (!MeshJson.is_object()) {
                continue;
            }
            usize TargetCount = 0;
            const nlohmann::json* TargetNamesArray = nullptr;
            if (MeshJson.contains("extras") && MeshJson["extras"].is_object() &&
                MeshJson["extras"].contains("targetNames") && MeshJson["extras"]["targetNames"].is_array()) {
                TargetNamesArray = &MeshJson["extras"]["targetNames"];
            }
            if (MeshJson.contains("primitives") && MeshJson["primitives"].is_array()) {
                for (const auto& PrimitiveJson : MeshJson["primitives"]) {
                    if (!PrimitiveJson.is_object()) {
                        continue;
                    }
                    if (PrimitiveJson.contains("targets") && PrimitiveJson["targets"].is_array()) {
                        TargetCount = std::max(TargetCount, PrimitiveJson["targets"].size());
                    }
                    if (TargetNamesArray == nullptr && PrimitiveJson.contains("extras") &&
                        PrimitiveJson["extras"].is_object() && PrimitiveJson["extras"].contains("targetNames") &&
                        PrimitiveJson["extras"]["targetNames"].is_array()) {
                        TargetNamesArray = &PrimitiveJson["extras"]["targetNames"];
                    }
                }
            }

            if (TargetNamesArray != nullptr) {
                TargetCount = std::max(TargetCount, TargetNamesArray->size());
            }
            Meta.MeshMorphTargetNames[MeshIndex].resize(TargetCount);
            for (usize TIndex = 0; TIndex < TargetCount; ++TIndex) {
                if (TargetNamesArray != nullptr && TIndex < TargetNamesArray->size() &&
                    (*TargetNamesArray)[TIndex].is_string()) {
                    Meta.MeshMorphTargetNames[MeshIndex][TIndex] = (*TargetNamesArray)[TIndex].get<std::string>();
                } else {
                    Meta.MeshMorphTargetNames[MeshIndex][TIndex] = "morph_" + std::to_string(TIndex);
                }
            }

            if (MeshJson.contains("weights") && MeshJson["weights"].is_array()) {
                Meta.MeshDefaultMorphWeights[MeshIndex].resize(TargetCount, 0.0f);
                const usize CopyCount = std::min(TargetCount, MeshJson["weights"].size());
                for (usize WIndex = 0; WIndex < CopyCount; ++WIndex) {
                    if (MeshJson["weights"][WIndex].is_number()) {
                        const auto WValue = static_cast<f32>(MeshJson["weights"][WIndex].get<f64>());
                        Meta.MeshDefaultMorphWeights[MeshIndex][WIndex] = std::isfinite(WValue) ? WValue : 0.0f;
                    }
                }
            }
        }
    }

    // 2. Extract material MToon hints from glTF materials[] (VRM 1.0 VRMC_materials_mtoon).
    if (RawGltfJson.contains("materials") && RawGltfJson["materials"].is_array()) {
        const auto& MatrixArray = RawGltfJson["materials"];
        Meta.MaterialHints.resize(MatrixArray.size());
        for (usize MaterialIndex = 0; MaterialIndex < MatrixArray.size(); ++MaterialIndex) {
            const auto& MaterialJson = MatrixArray[MaterialIndex];
            if (!MaterialJson.is_object() || !MaterialJson.contains("extensions") ||
                !MaterialJson["extensions"].is_object()) {
                continue;
            }
            const auto& Extensions = MaterialJson["extensions"];
            if (Extensions.contains("VRMC_materials_mtoon") && Extensions["VRMC_materials_mtoon"].is_object()) {
                const auto& Mtoon = Extensions["VRMC_materials_mtoon"];
                VrmMaterialHint& Hint = Meta.MaterialHints[MaterialIndex];
                Hint.IsMToon = true;
                Hint.CustomParams[0] = core::JsonFloatOr(Mtoon, "shadingShiftFactor", 0.0f);
                Hint.CustomParams[1] = core::JsonFloatOr(Mtoon, "shadingToonyFactor", 0.9f);
                if (Mtoon.contains("shadeColorFactor") && Mtoon["shadeColorFactor"].is_array() &&
                    Mtoon["shadeColorFactor"].size() >= 3u && Mtoon["shadeColorFactor"][0].is_number() &&
                    Mtoon["shadeColorFactor"][1].is_number() && Mtoon["shadeColorFactor"][2].is_number()) {
                    const f32 Sr = Mtoon["shadeColorFactor"][0].get<f32>();
                    const f32 Sg = Mtoon["shadeColorFactor"][1].get<f32>();
                    const f32 Sb = Mtoon["shadeColorFactor"][2].get<f32>();
                    Hint.CustomParams[2] = 0.2126f * Sr + 0.7152f * Sg + 0.0722f * Sb;
                    Hint.HasShadeColor = true;
                    Hint.ShadeColor = {Sr, Sg, Sb};
                }
                if (Mtoon.contains("shadeMultiplyTexture") && Mtoon["shadeMultiplyTexture"].is_object() &&
                    Mtoon["shadeMultiplyTexture"].contains("index") &&
                    Mtoon["shadeMultiplyTexture"]["index"].is_number_integer()) {
                    Hint.ShadeMultiplyTextureIndex = Mtoon["shadeMultiplyTexture"]["index"].get<i32>();
                }
            }
        }
    }

    if (!RawGltfJson.contains("extensions") || !RawGltfJson["extensions"].is_object()) {
        return Meta;
    }
    const auto& RootExtensions = RawGltfJson["extensions"];

    // 3. VRM 1.0 (VRMC_vrm)
    if (RootExtensions.contains("VRMC_vrm") && RootExtensions["VRMC_vrm"].is_object()) {
        Meta.IsVrm1 = true;
        const auto& Vrm1 = RootExtensions["VRMC_vrm"];
        if (Vrm1.contains("humanoid") && Vrm1["humanoid"].is_object() && Vrm1["humanoid"].contains("humanBones") &&
            Vrm1["humanoid"]["humanBones"].is_object()) {
            for (const auto& [BoneKey, BoneObject] : Vrm1["humanoid"]["humanBones"].items()) {
                const asset::HumanoidBoneId BoneId = asset::ParseHumanoidBoneId(BoneKey);
                if (BoneId != asset::HumanoidBoneId::Invalid && BoneObject.is_object() && BoneObject.contains("node") &&
                    BoneObject["node"].is_number_integer()) {
                    Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)] = BoneObject["node"].get<i32>();
                }
            }
        }

        auto ParseVrm1ExpressionsGroup = [&](const nlohmann::json& GroupObject, bool IsCustom) {
            if (!GroupObject.is_object()) {
                return;
            }
            for (const auto& [ExpressionKey, ExpressionObject] : GroupObject.items()) {
                if (!ExpressionObject.is_object()) {
                    continue;
                }
                VrmRawExpressionHint Hint{};
                Hint.Preset =
                    IsCustom ? asset::ExpressionPresetId::Invalid : asset::ParseExpressionPresetId(ExpressionKey);
                Hint.CustomName = ExpressionKey;
                Hint.IsBinary = core::JsonBoolOr(ExpressionObject, "isBinary", false);
                if (ExpressionObject.contains("morphTargetBinds") && ExpressionObject["morphTargetBinds"].is_array()) {
                    for (const auto& BindObject : ExpressionObject["morphTargetBinds"]) {
                        if (!BindObject.is_object()) {
                            continue;
                        }
                        VrmRawMorphBind Bind{};
                        Bind.NodeIndex = core::JsonIntOr(BindObject, "node", -1);
                        Bind.MorphTargetIndex = core::JsonIntOr(BindObject, "index", -1);
                        Bind.WeightScale = core::JsonFloatOr(BindObject, "weight", 1.0f);
                        if (Bind.NodeIndex >= 0 && Bind.MorphTargetIndex >= 0 && std::isfinite(Bind.WeightScale)) {
                            Hint.MorphBinds.push_back(Bind);
                        }
                    }
                }
                if (!Hint.MorphBinds.empty() || Hint.Preset == asset::ExpressionPresetId::Neutral) {
                    Meta.Expressions.push_back(std::move(Hint));
                }
            }
        };

        if (Vrm1.contains("expressions") && Vrm1["expressions"].is_object()) {
            if (Vrm1["expressions"].contains("preset")) {
                ParseVrm1ExpressionsGroup(Vrm1["expressions"]["preset"], false);
            }
            if (Vrm1["expressions"].contains("custom")) {
                ParseVrm1ExpressionsGroup(Vrm1["expressions"]["custom"], true);
            }
        }
    }

    // 4. VRM 0.x (legacy "VRM" extension -> -Z forward convention)
    if (!Meta.IsVrm1 && RootExtensions.contains("VRM") && RootExtensions["VRM"].is_object()) {
        Meta.IsVrm0 = true;
        const auto& Vrm0 = RootExtensions["VRM"];
        if (Vrm0.contains("humanoid") && Vrm0["humanoid"].is_object() && Vrm0["humanoid"].contains("humanBones") &&
            Vrm0["humanoid"]["humanBones"].is_array()) {
            for (const auto& BoneItem : Vrm0["humanoid"]["humanBones"]) {
                if (!BoneItem.is_object()) {
                    continue;
                }
                const std::string BoneName = core::JsonStringOr(BoneItem, "bone");
                const i32 NodeIndex = core::JsonIntOr(BoneItem, "node", -1);
                const asset::HumanoidBoneId BoneId = asset::ParseVrm0HumanoidBoneId(BoneName);
                if (BoneId != asset::HumanoidBoneId::Invalid && NodeIndex >= 0) {
                    Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)] = NodeIndex;
                }
            }
        }

        if (Vrm0.contains("blendShapeMaster") && Vrm0["blendShapeMaster"].is_object() &&
            Vrm0["blendShapeMaster"].contains("blendShapeGroups") &&
            Vrm0["blendShapeMaster"]["blendShapeGroups"].is_array()) {
            for (const auto& Group : Vrm0["blendShapeMaster"]["blendShapeGroups"]) {
                if (!Group.is_object()) {
                    continue;
                }
                const std::string PresetName = core::JsonStringOr(Group, "presetName");
                const std::string DisplayName = core::JsonStringOr(Group, "name", PresetName);
                VrmRawExpressionHint Hint{};
                Hint.Preset = asset::ParseExpressionPresetId(PresetName);
                if (Hint.Preset == asset::ExpressionPresetId::Invalid) {
                    Hint.Preset = asset::ParseExpressionPresetId(DisplayName);
                }
                Hint.CustomName = DisplayName;
                Hint.IsBinary = core::JsonBoolOr(Group, "isBinary", false);
                if (Group.contains("binds") && Group["binds"].is_array()) {
                    for (const auto& BindObject : Group["binds"]) {
                        if (!BindObject.is_object()) {
                            continue;
                        }
                        VrmRawMorphBind Bind{};
                        Bind.MeshIndex = core::JsonIntOr(BindObject, "mesh", -1);
                        Bind.MorphTargetIndex = core::JsonIntOr(BindObject, "index", -1);
                        // VRM 0.x stores weight as 0..100 percentage!
                        Bind.WeightScale = core::JsonFloatOr(BindObject, "weight", 100.0f) * 0.01f;
                        if (Bind.MeshIndex >= 0 && Bind.MorphTargetIndex >= 0 && std::isfinite(Bind.WeightScale)) {
                            Hint.MorphBinds.push_back(Bind);
                        }
                    }
                }
                if (!Hint.MorphBinds.empty()) {
                    Meta.Expressions.push_back(std::move(Hint));
                }
            }
        }

        if (Vrm0.contains("materialProperties") && Vrm0["materialProperties"].is_array()) {
            const auto& MaterialProperties = Vrm0["materialProperties"];
            const usize Count = std::min(Meta.MaterialHints.size(), MaterialProperties.size());
            for (usize MaterialIndex = 0; MaterialIndex < Count; ++MaterialIndex) {
                const auto& Prop = MaterialProperties[MaterialIndex];
                if (!Prop.is_object()) {
                    continue;
                }
                const std::string Shader = core::JsonStringOr(Prop, "shader");
                if (Shader.find("MToon") != std::string::npos) {
                    VrmMaterialHint& Hint = Meta.MaterialHints[MaterialIndex];
                    Hint.IsMToon = true;
                    if (Prop.contains("floatProperties") && Prop["floatProperties"].is_object()) {
                        const auto& Float = Prop["floatProperties"];
                        Hint.CustomParams[0] = core::JsonFloatOr(Float, "_ShadeShift", 0.0f);
                        Hint.CustomParams[1] = core::JsonFloatOr(Float, "_ShadeToony", 0.9f);
                        const i32 BlendMode = static_cast<i32>(core::JsonFloatOr(Float, "_BlendMode", -1.0f));
                        if (BlendMode == 1) {
                            Hint.OverrideAlphaMode = true;
                            Hint.AlphaMode = asset::MaterialAlphaMode::Mask;
                            Hint.AlphaCutoff = core::JsonFloatOr(Float, "_Cutoff", 0.5f);
                        } else if (BlendMode == 2 || BlendMode == 3) {
                            Hint.OverrideAlphaMode = true;
                            Hint.AlphaMode = asset::MaterialAlphaMode::Blend;
                        }
                        const i32 CullMode = static_cast<i32>(core::JsonFloatOr(Float, "_CullMode", -1.0f));
                        if (CullMode >= 0) {
                            Hint.OverrideDoubleSided = true;
                            Hint.DoubleSided = (CullMode == 0);
                        }
                    }
                    if (Prop.contains("vectorProperties") && Prop["vectorProperties"].is_object() &&
                        Prop["vectorProperties"].contains("_ShadeColor")) {
                        const auto& Shade = Prop["vectorProperties"]["_ShadeColor"];
                        if (Shade.is_array() && Shade.size() >= 3u && Shade[0].is_number() && Shade[1].is_number() &&
                            Shade[2].is_number()) {
                            // VRM 0.x MToon colors are authored in sRGB (gamma) space.
                            const auto SrgbToLinear = [](f32 Value) {
                                return std::pow(std::clamp(Value, 0.0f, 1.0f), 2.2f);
                            };
                            const f32 Sr = SrgbToLinear(Shade[0].get<f32>());
                            const f32 Sg = SrgbToLinear(Shade[1].get<f32>());
                            const f32 Sb = SrgbToLinear(Shade[2].get<f32>());
                            Hint.HasShadeColor = true;
                            Hint.ShadeColor = {Sr, Sg, Sb};
                            Hint.CustomParams[2] = 0.2126f * Sr + 0.7152f * Sg + 0.0722f * Sb;
                        }
                    }
                    if (Prop.contains("textureProperties") && Prop["textureProperties"].is_object() &&
                        Prop["textureProperties"].contains("_ShadeTexture") &&
                        Prop["textureProperties"]["_ShadeTexture"].is_number_integer()) {
                        Hint.ShadeMultiplyTextureIndex = Prop["textureProperties"]["_ShadeTexture"].get<i32>();
                    }
                }
            }
        }
    }

    return Meta;
}

bool ShouldNormalizeHumanoidFromNegativeZ(
    const VrmExtractedMetadata& VrmMeta,
    std::span<const std::string> NodeNames,
    std::span<const core::Mat4> NodeGlobalBindMatrices
) {
    if (VrmMeta.IsVrm0) {
        return true;
    }
    if (VrmMeta.IsVrm1) {
        return false;
    }
    if (NodeNames.size() != NodeGlobalBindMatrices.size() || NodeNames.empty()) {
        return false;
    }

    // Build a temporary skeleton probe over all nodes to check Left vs Right X placement.
    asset::SkeletonAssetData Probe{};
    Probe.Joints.resize(NodeNames.size());
    for (usize Index = 0; Index < NodeNames.size(); ++Index) {
        Probe.Joints[Index].Name = NodeNames[Index];
    }
    const asset::HumanoidAvatarData Heuristic = asset::BuildHeuristicAvatarFromSkeleton(Probe);

    auto CheckLeftRightPair = [&](asset::HumanoidBoneId LeftBone, asset::HumanoidBoneId RightBone) -> i32 {
        const i32 LIndex = Heuristic.FindJointIndex(LeftBone);
        const i32 RIndex = Heuristic.FindJointIndex(RightBone);
        if (LIndex >= 0 && RIndex >= 0 && std::cmp_less(LIndex, NodeGlobalBindMatrices.size()) &&
            std::cmp_less(RIndex, NodeGlobalBindMatrices.size())) {
            const f32 LeftX = NodeGlobalBindMatrices[static_cast<usize>(LIndex)][3].x;
            const f32 RightX = NodeGlobalBindMatrices[static_cast<usize>(RIndex)][3].x;
            const f32 DiffX = LeftX - RightX;
            if (DiffX < -0.02f) {
                return -1;  // Facing -Z (Left is on -X)
            }
            if (DiffX > 0.02f) {
                return 1;  // Facing +Z (Left is on +X)
            }
        }
        return 0;
    };

    const i32 ArmVote = CheckLeftRightPair(asset::HumanoidBoneId::LeftUpperArm, asset::HumanoidBoneId::RightUpperArm);
    if (ArmVote != 0) {
        return ArmVote < 0;
    }
    const i32 LegVote = CheckLeftRightPair(asset::HumanoidBoneId::LeftUpperLeg, asset::HumanoidBoneId::RightUpperLeg);
    return LegVote < 0;
}

namespace {

// MPFB2 / ARKit 52 blendshapes provide split eyeBlinkLeft + eyeBlinkRight rather than a
// single combined Blink target; synthesize ExpressionPresetId::Blink so runtime auto-blink
// and Blink sliders close both eyelids together!
void SynthesizeCombinedBlink(asset::HumanoidAvatarData& Avatar) {
    if (Avatar.FindExpressionPreset(asset::ExpressionPresetId::Blink) == nullptr) {
        const asset::ExpressionBindingDescription* BlinkL =
            Avatar.FindExpressionPreset(asset::ExpressionPresetId::BlinkLeft);
        const asset::ExpressionBindingDescription* BlinkR =
            Avatar.FindExpressionPreset(asset::ExpressionPresetId::BlinkRight);
        if (BlinkL != nullptr || BlinkR != nullptr) {
            asset::ExpressionBindingDescription CombinedBlink{};
            CombinedBlink.Preset = asset::ExpressionPresetId::Blink;
            CombinedBlink.CustomName = "blink";
            if (BlinkL != nullptr) {
                CombinedBlink.MorphBinds
                    .insert(CombinedBlink.MorphBinds.end(), BlinkL->MorphBinds.begin(), BlinkL->MorphBinds.end());
            }
            if (BlinkR != nullptr) {
                CombinedBlink.MorphBinds
                    .insert(CombinedBlink.MorphBinds.end(), BlinkR->MorphBinds.begin(), BlinkR->MorphBinds.end());
            }
            if (!CombinedBlink.MorphBinds.empty()) {
                Avatar.Expressions.push_back(std::move(CombinedBlink));
            }
        }
    }
}

}  // namespace

asset::HumanoidAvatarData BuildCookedHumanoidAvatar(
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const VrmExtractedMetadata& VrmMeta,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    std::span<const std::string> CookedMeshPaths,
    std::span<const i32> NodeToMeshIndex,
    std::span<const std::vector<std::string>> CookedMeshMorphNames,
    bool NormalizedFromNegativeZ,
    const std::filesystem::path& OptionalSidecarAvatarJson
) {
    // Start with heuristic skeleton mapping so unmapped optional bones or non-VRM rigs resolve.
    asset::HumanoidAvatarData Avatar = asset::BuildHeuristicAvatarFromSkeleton(UnifiedSkeleton);
    Avatar.SkeletonLogicalPath = UnifiedSkeleton.LogicalPath;
    Avatar.NormalizedFromNegativeZ = NormalizedFromNegativeZ;

    std::vector<core::Mat4> BindModelMatrices;
    asset::ComputeSkeletonBindModelMatrices(UnifiedSkeleton, BindModelMatrices);

    // Override with explicit VRM 1.0 / 0.x humanoid bone mappings when present.
    bool AnyExplicitVrmBone = false;
    for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
        const i32 SourceNode = VrmMeta.ExplicitBoneNodeIndices[BoneIndex];
        if (SourceNode < 0) {
            continue;
        }
        if (!AnyExplicitVrmBone) {
            // Clear heuristic guesses first so explicit VRM mapping is authoritative.
            for (asset::HumanoidBoneMapping& Slot : Avatar.Bones) {
                Slot = asset::HumanoidBoneMapping{};
            }
            AnyExplicitVrmBone = true;
        }
        if (const auto FoundJ = NodeToUnifiedJointIndex.find(static_cast<usize>(SourceNode));
            FoundJ != NodeToUnifiedJointIndex.end() && FoundJ->second < UnifiedSkeleton.Joints.size()) {
            const u32 JIndex = FoundJ->second;
            asset::HumanoidBoneMapping& Slot = Avatar.Bones[BoneIndex];
            Slot.JointIndex = static_cast<i32>(JIndex);
            Slot.JointName = UnifiedSkeleton.Joints[JIndex].Name;
            Slot.BindModelRotation = core::ExtractRotation(BindModelMatrices[JIndex]);
            Slot.TPoseModelRotation = Slot.BindModelRotation;
        }
    }

    // Recompute reference hips height & total height on final mapped bones.
    f32 MinFootY = 0.0f;
    bool HasFoot = false;
    for (const asset::HumanoidBoneId FootId :
         {asset::HumanoidBoneId::LeftToes,
          asset::HumanoidBoneId::RightToes,
          asset::HumanoidBoneId::LeftFoot,
          asset::HumanoidBoneId::RightFoot}) {
        const i32 JIndex = Avatar.FindJointIndex(FootId);
        if (JIndex >= 0 && std::cmp_less(JIndex, BindModelMatrices.size())) {
            const f32 Y = BindModelMatrices[static_cast<usize>(JIndex)][3].y;
            MinFootY = HasFoot ? std::min(MinFootY, Y) : Y;
            HasFoot = true;
        }
    }
    const f32 FloorBaseY = std::min(0.0f, MinFootY);
    if (const i32 HipsIndex = Avatar.FindJointIndex(asset::HumanoidBoneId::Hips);
        HipsIndex >= 0 && std::cmp_less(HipsIndex, BindModelMatrices.size())) {
        Avatar.ReferenceHipsHeightM =
            std::max(0.15f, BindModelMatrices[static_cast<usize>(HipsIndex)][3].y - FloorBaseY);
    }
    if (const i32 HeadIndex = Avatar.FindJointIndex(asset::HumanoidBoneId::Head);
        HeadIndex >= 0 && std::cmp_less(HeadIndex, BindModelMatrices.size())) {
        Avatar.TotalHeightM = std::max(
            Avatar.ReferenceHipsHeightM + 0.30f,
            BindModelMatrices[static_cast<usize>(HeadIndex)][3].y + 0.18f - FloorBaseY
        );
    }

    // Calibrate T-Pose reference rotations for non-VRM rigs whose bind pose is A-posed!
    // (VRM 1.0 & 0.x specifications mandate T-pose as the glTF rest pose already.)
    if (!VrmMeta.IsVrm0 && !VrmMeta.IsVrm1) {
        asset::CalibrateHumanoidTPoseRotations(BindModelMatrices, Avatar);
    }

    Avatar.Sockets.clear();
    asset::PopulateDefaultHumanoidSockets(Avatar);

    // Populate Expression -> Morph Target bindings (explicit VRM first, else auto-match by name).
    if (!VrmMeta.Expressions.empty()) {
        for (const VrmRawExpressionHint& RawExpression : VrmMeta.Expressions) {
            asset::ExpressionBindingDescription DestinationExpression{};
            DestinationExpression.Preset = RawExpression.Preset;
            DestinationExpression.CustomName = RawExpression.CustomName;
            DestinationExpression.IsBinary = RawExpression.IsBinary;
            for (const VrmRawMorphBind& RawBind : RawExpression.MorphBinds) {
                i32 MeshIndex = RawBind.MeshIndex;
                if (MeshIndex < 0 && RawBind.NodeIndex >= 0 &&
                    std::cmp_less(RawBind.NodeIndex, NodeToMeshIndex.size())) {
                    MeshIndex = NodeToMeshIndex[static_cast<usize>(RawBind.NodeIndex)];
                }
                if (MeshIndex < 0 || std::cmp_greater_equal(MeshIndex, CookedMeshPaths.size()) ||
                    CookedMeshPaths[static_cast<usize>(MeshIndex)].empty() || RawBind.MorphTargetIndex < 0) {
                    continue;
                }
                if (std::cmp_less(MeshIndex, CookedMeshMorphNames.size()) &&
                    !CookedMeshMorphNames[static_cast<usize>(MeshIndex)].empty() &&
                    std::cmp_greater_equal(
                        RawBind.MorphTargetIndex,
                        CookedMeshMorphNames[static_cast<usize>(MeshIndex)].size()
                    )) {
                    continue;
                }
                asset::MorphTargetBindDescription Bind{};
                Bind.MeshLogicalPath = CookedMeshPaths[static_cast<usize>(MeshIndex)];
                Bind.MorphTargetIndex = RawBind.MorphTargetIndex;
                Bind.WeightScale = RawBind.WeightScale;
                if (std::cmp_less(MeshIndex, CookedMeshMorphNames.size()) &&
                    std::cmp_less(
                        RawBind.MorphTargetIndex,
                        CookedMeshMorphNames[static_cast<usize>(MeshIndex)].size()
                    )) {
                    Bind.MorphTargetName = CookedMeshMorphNames[static_cast<usize>(MeshIndex)]
                                                               [static_cast<usize>(RawBind.MorphTargetIndex)];
                }
                DestinationExpression.MorphBinds.push_back(std::move(Bind));
            }
            if (!DestinationExpression.MorphBinds.empty() ||
                DestinationExpression.Preset == asset::ExpressionPresetId::Neutral) {
                Avatar.Expressions.push_back(std::move(DestinationExpression));
            }
        }
    } else {
        // Auto-bind standard morph target names on plain glTF/GLB humanoids (e.g.
        // ARKit/RPM/custom).
        for (usize MeshIndex = 0; MeshIndex < std::min(CookedMeshPaths.size(), CookedMeshMorphNames.size());
             ++MeshIndex) {
            if (CookedMeshPaths[MeshIndex].empty()) {
                continue;
            }
            const auto& Names = CookedMeshMorphNames[MeshIndex];
            for (usize MorphIndex = 0; MorphIndex < Names.size(); ++MorphIndex) {
                const asset::ExpressionPresetId Preset = MatchCommonMorphNameToPreset(Names[MorphIndex]);
                if (Preset == asset::ExpressionPresetId::Invalid) {
                    continue;
                }
                asset::ExpressionBindingDescription* Found = nullptr;
                for (asset::ExpressionBindingDescription& Existing : Avatar.Expressions) {
                    if (Existing.Preset == Preset) {
                        Found = &Existing;
                        break;
                    }
                }
                if (Found == nullptr) {
                    Avatar.Expressions.push_back(
                        asset::ExpressionBindingDescription{
                            .Preset = Preset,
                            .CustomName = std::string(asset::ExpressionPresetIdToString(Preset)),
                        }
                    );
                    Found = &Avatar.Expressions.back();
                }
                Found->MorphBinds.push_back(
                    asset::MorphTargetBindDescription{
                        .MeshLogicalPath = CookedMeshPaths[MeshIndex],
                        .MorphTargetName = Names[MorphIndex],
                        .MorphTargetIndex = static_cast<i32>(MorphIndex),
                        .WeightScale = 1.0f,
                    }
                );
            }
        }

        SynthesizeCombinedBlink(Avatar);
    }

    // Optional sidecar `<InputStem>.avatar.json` override next to source asset.
    std::error_code Ec;
    if (!OptionalSidecarAvatarJson.empty() && std::filesystem::exists(OptionalSidecarAvatarJson, Ec)) {
        std::ifstream SidecarIn(OptionalSidecarAvatarJson);
        if (SidecarIn.is_open()) {
            const std::string SidecarText(
                (std::istreambuf_iterator<char>(SidecarIn)),
                std::istreambuf_iterator<char>()
            );
            asset::HumanoidAvatarData OverrideAvatar{};
            if (asset::ParseHumanoidAvatarFromJson(SidecarText, OverrideAvatar, &UnifiedSkeleton)) {
                OverrideAvatar.SkeletonLogicalPath = UnifiedSkeleton.LogicalPath;
                return OverrideAvatar;
            }
        }
    }

    return Avatar;
}

}  // namespace plana::cooker
