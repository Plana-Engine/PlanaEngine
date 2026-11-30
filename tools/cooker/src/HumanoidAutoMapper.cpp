#include "plana/cooker/HumanoidAutoMapper.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <nlohmann/json.hpp>

namespace plana::cooker {

namespace {

std::string LowerAlnum(std::string_view Str) {
    std::string Out;
    Out.reserve(Str.size());
    for (const char Ch : Str) {
        if (std::isalnum(static_cast<unsigned char>(Ch)) != 0) {
            Out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(Ch))));
        }
    }
    return Out;
}

core::Quat ExtractRotQuat(const core::Mat4& Mat) {
    const core::Vec3 C0{Mat[0]};
    const core::Vec3 C1{Mat[1]};
    const core::Vec3 C2{Mat[2]};
    const f32 Sx = glm::length(C0);
    const f32 Sy = glm::length(C1);
    const f32 Sz = glm::length(C2);
    if (Sx <= 1e-6f || Sy <= 1e-6f || Sz <= 1e-6f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Mat3 Rot{C0 / Sx, C1 / Sy, C2 / Sz};
    if (glm::determinant(Rot) < 0.0f) {
        Rot[0] = -Rot[0];
    }
    return glm::normalize(glm::quat_cast(Rot));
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

std::string JsonStringOr(const nlohmann::json& Obj, std::string_view Key, std::string_view DefaultVal = {}) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_string()) {
            return It->get<std::string>();
        }
    }
    return std::string(DefaultVal);
}

f32 JsonFloatOr(const nlohmann::json& Obj, std::string_view Key, f32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number()) {
            const auto Val = static_cast<f32>(It->get<f64>());
            return std::isfinite(Val) ? Val : DefaultVal;
        }
    }
    return DefaultVal;
}

i32 JsonIntOr(const nlohmann::json& Obj, std::string_view Key, i32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number_integer()) {
            return It->get<i32>();
        }
    }
    return DefaultVal;
}

bool JsonBoolOr(const nlohmann::json& Obj, std::string_view Key, bool DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_boolean()) {
            return It->get<bool>();
        }
    }
    return DefaultVal;
}

}  // namespace

bool ExtractRawGltfJsonFromFile(const std::filesystem::path& FilePath, nlohmann::json& OutJson) {
    OutJson = nlohmann::json::object();
    std::ifstream In(FilePath, std::ios::binary | std::ios::ate);
    if (!In.is_open()) {
        return false;
    }
    const std::streamsize FileLen = In.tellg();
    if (FileLen <= 0) {
        return false;
    }
    In.seekg(0, std::ios::beg);

    if (FileLen >= 20) {
        std::array<u32, 5> GlbHdr{};
        In.read(reinterpret_cast<char*>(GlbHdr.data()), sizeof(GlbHdr));
        if (In.good() && GlbHdr[0] == 0x46546C67u && GlbHdr[1] == 2u && GlbHdr[4] == 0x4E4F534Au) {
            const u32 JsonChunkBytes = GlbHdr[3];
            if (static_cast<u64>(JsonChunkBytes) + 20u <= static_cast<u64>(FileLen)) {
                std::string JsonStr(JsonChunkBytes, '\0');
                In.read(JsonStr.data(), static_cast<std::streamsize>(JsonChunkBytes));
                if (!In) {
                    return false;
                }
                OutJson = nlohmann::json::parse(JsonStr, nullptr, false, true);
                return OutJson.is_object();
            }
            return false;
        }
        In.seekg(0, std::ios::beg);
    }

    std::string Text(static_cast<usize>(FileLen), '\0');
    In.read(Text.data(), FileLen);
    if (!In) {
        return false;
    }
    OutJson = nlohmann::json::parse(Text, nullptr, false, true);
    return OutJson.is_object();
}

VrmExtractedMetadata ExtractVrmAndMorphMetadata(const nlohmann::json& RawGltfJson) {
    VrmExtractedMetadata Meta{};
    if (!RawGltfJson.is_object()) {
        return Meta;
    }

    // 1. Extract per-mesh morph target names & default weights from glTF meshes[].
    if (RawGltfJson.contains("meshes") && RawGltfJson["meshes"].is_array()) {
        const auto& MeshesArr = RawGltfJson["meshes"];
        Meta.MeshMorphTargetNames.resize(MeshesArr.size());
        Meta.MeshDefaultMorphWeights.resize(MeshesArr.size());

        for (usize MeshIdx = 0; MeshIdx < MeshesArr.size(); ++MeshIdx) {
            const auto& MeshJson = MeshesArr[MeshIdx];
            if (!MeshJson.is_object()) {
                continue;
            }
            usize TargetCount = 0;
            const nlohmann::json* TargetNamesArr = nullptr;
            if (MeshJson.contains("extras") && MeshJson["extras"].is_object() &&
                MeshJson["extras"].contains("targetNames") && MeshJson["extras"]["targetNames"].is_array()) {
                TargetNamesArr = &MeshJson["extras"]["targetNames"];
            }
            if (MeshJson.contains("primitives") && MeshJson["primitives"].is_array()) {
                for (const auto& PrimJson : MeshJson["primitives"]) {
                    if (!PrimJson.is_object()) {
                        continue;
                    }
                    if (PrimJson.contains("targets") && PrimJson["targets"].is_array()) {
                        TargetCount = std::max(TargetCount, PrimJson["targets"].size());
                    }
                    if (TargetNamesArr == nullptr && PrimJson.contains("extras") && PrimJson["extras"].is_object() &&
                        PrimJson["extras"].contains("targetNames") && PrimJson["extras"]["targetNames"].is_array()) {
                        TargetNamesArr = &PrimJson["extras"]["targetNames"];
                    }
                }
            }

            if (TargetNamesArr != nullptr) {
                TargetCount = std::max(TargetCount, TargetNamesArr->size());
            }
            Meta.MeshMorphTargetNames[MeshIdx].resize(TargetCount);
            for (usize TIdx = 0; TIdx < TargetCount; ++TIdx) {
                if (TargetNamesArr != nullptr && TIdx < TargetNamesArr->size() && (*TargetNamesArr)[TIdx].is_string()) {
                    Meta.MeshMorphTargetNames[MeshIdx][TIdx] = (*TargetNamesArr)[TIdx].get<std::string>();
                } else {
                    Meta.MeshMorphTargetNames[MeshIdx][TIdx] = "morph_" + std::to_string(TIdx);
                }
            }

            if (MeshJson.contains("weights") && MeshJson["weights"].is_array()) {
                Meta.MeshDefaultMorphWeights[MeshIdx].resize(TargetCount, 0.0f);
                const usize CopyCount = std::min(TargetCount, MeshJson["weights"].size());
                for (usize WIdx = 0; WIdx < CopyCount; ++WIdx) {
                    if (MeshJson["weights"][WIdx].is_number()) {
                        const auto WVal = static_cast<f32>(MeshJson["weights"][WIdx].get<f64>());
                        Meta.MeshDefaultMorphWeights[MeshIdx][WIdx] = std::isfinite(WVal) ? WVal : 0.0f;
                    }
                }
            }
        }
    }

    // 2. Extract material MToon hints from glTF materials[] (VRM 1.0 VRMC_materials_mtoon).
    if (RawGltfJson.contains("materials") && RawGltfJson["materials"].is_array()) {
        const auto& MatsArr = RawGltfJson["materials"];
        Meta.MaterialHints.resize(MatsArr.size());
        for (usize MatIdx = 0; MatIdx < MatsArr.size(); ++MatIdx) {
            const auto& MatJson = MatsArr[MatIdx];
            if (!MatJson.is_object() || !MatJson.contains("extensions") || !MatJson["extensions"].is_object()) {
                continue;
            }
            const auto& Exts = MatJson["extensions"];
            if (Exts.contains("VRMC_materials_mtoon") && Exts["VRMC_materials_mtoon"].is_object()) {
                const auto& Mtoon = Exts["VRMC_materials_mtoon"];
                VrmMaterialHint& Hint = Meta.MaterialHints[MatIdx];
                Hint.IsMToon = true;
                Hint.CustomParams[0] = JsonFloatOr(Mtoon, "shadingShiftFactor", 0.0f);
                Hint.CustomParams[1] = JsonFloatOr(Mtoon, "shadingToonyFactor", 0.9f);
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
    const auto& RootExts = RawGltfJson["extensions"];

    // 3. VRM 1.0 (VRMC_vrm)
    if (RootExts.contains("VRMC_vrm") && RootExts["VRMC_vrm"].is_object()) {
        Meta.IsVrm1 = true;
        const auto& Vrm1 = RootExts["VRMC_vrm"];
        if (Vrm1.contains("humanoid") && Vrm1["humanoid"].is_object() && Vrm1["humanoid"].contains("humanBones") &&
            Vrm1["humanoid"]["humanBones"].is_object()) {
            for (const auto& [BoneKey, BoneObj] : Vrm1["humanoid"]["humanBones"].items()) {
                const asset::HumanoidBoneId BoneId = asset::ParseHumanoidBoneId(BoneKey);
                if (BoneId != asset::HumanoidBoneId::Invalid && BoneObj.is_object() && BoneObj.contains("node") &&
                    BoneObj["node"].is_number_integer()) {
                    Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)] = BoneObj["node"].get<i32>();
                }
            }
        }

        auto ParseVrm1ExpressionsGroup = [&](const nlohmann::json& GroupObj, bool IsCustom) {
            if (!GroupObj.is_object()) {
                return;
            }
            for (const auto& [ExpKey, ExpObj] : GroupObj.items()) {
                if (!ExpObj.is_object()) {
                    continue;
                }
                VrmRawExpressionHint Hint{};
                Hint.Preset = IsCustom ? asset::ExpressionPresetId::Invalid : asset::ParseExpressionPresetId(ExpKey);
                Hint.CustomName = ExpKey;
                Hint.IsBinary = JsonBoolOr(ExpObj, "isBinary", false);
                if (ExpObj.contains("morphTargetBinds") && ExpObj["morphTargetBinds"].is_array()) {
                    for (const auto& BindObj : ExpObj["morphTargetBinds"]) {
                        if (!BindObj.is_object()) {
                            continue;
                        }
                        VrmRawMorphBind Bind{};
                        Bind.NodeIndex = JsonIntOr(BindObj, "node", -1);
                        Bind.MorphTargetIndex = JsonIntOr(BindObj, "index", -1);
                        Bind.WeightScale = JsonFloatOr(BindObj, "weight", 1.0f);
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
    if (!Meta.IsVrm1 && RootExts.contains("VRM") && RootExts["VRM"].is_object()) {
        Meta.IsVrm0 = true;
        const auto& Vrm0 = RootExts["VRM"];
        if (Vrm0.contains("humanoid") && Vrm0["humanoid"].is_object() && Vrm0["humanoid"].contains("humanBones") &&
            Vrm0["humanoid"]["humanBones"].is_array()) {
            for (const auto& BoneItem : Vrm0["humanoid"]["humanBones"]) {
                if (!BoneItem.is_object()) {
                    continue;
                }
                const std::string BoneName = JsonStringOr(BoneItem, "bone");
                const i32 NodeIdx = JsonIntOr(BoneItem, "node", -1);
                const asset::HumanoidBoneId BoneId = asset::ParseVrm0HumanoidBoneId(BoneName);
                if (BoneId != asset::HumanoidBoneId::Invalid && NodeIdx >= 0) {
                    Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)] = NodeIdx;
                }
            }
        }

        if (Vrm0.contains("blendShapeMaster") && Vrm0["blendShapeMaster"].is_object() &&
            Vrm0["blendShapeMaster"].contains("blendShapeGroups") &&
            Vrm0["blendShapeMaster"]["blendShapeGroups"].is_array()) {
            for (const auto& Grp : Vrm0["blendShapeMaster"]["blendShapeGroups"]) {
                if (!Grp.is_object()) {
                    continue;
                }
                const std::string PresetName = JsonStringOr(Grp, "presetName");
                const std::string DisplayName = JsonStringOr(Grp, "name", PresetName);
                VrmRawExpressionHint Hint{};
                Hint.Preset = asset::ParseExpressionPresetId(PresetName);
                if (Hint.Preset == asset::ExpressionPresetId::Invalid) {
                    Hint.Preset = asset::ParseExpressionPresetId(DisplayName);
                }
                Hint.CustomName = DisplayName;
                Hint.IsBinary = JsonBoolOr(Grp, "isBinary", false);
                if (Grp.contains("binds") && Grp["binds"].is_array()) {
                    for (const auto& BindObj : Grp["binds"]) {
                        if (!BindObj.is_object()) {
                            continue;
                        }
                        VrmRawMorphBind Bind{};
                        Bind.MeshIndex = JsonIntOr(BindObj, "mesh", -1);
                        Bind.MorphTargetIndex = JsonIntOr(BindObj, "index", -1);
                        // VRM 0.x stores weight as 0..100 percentage!
                        Bind.WeightScale = JsonFloatOr(BindObj, "weight", 100.0f) * 0.01f;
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
            const auto& MatProps = Vrm0["materialProperties"];
            const usize Count = std::min(Meta.MaterialHints.size(), MatProps.size());
            for (usize MatIdx = 0; MatIdx < Count; ++MatIdx) {
                const auto& Prop = MatProps[MatIdx];
                if (!Prop.is_object()) {
                    continue;
                }
                const std::string Shader = JsonStringOr(Prop, "shader");
                if (Shader.find("MToon") != std::string::npos) {
                    VrmMaterialHint& Hint = Meta.MaterialHints[MatIdx];
                    Hint.IsMToon = true;
                    if (Prop.contains("floatProperties") && Prop["floatProperties"].is_object()) {
                        const auto& Flt = Prop["floatProperties"];
                        Hint.CustomParams[0] = JsonFloatOr(Flt, "_ShadeShift", 0.0f);
                        Hint.CustomParams[1] = JsonFloatOr(Flt, "_ShadeToony", 0.9f);
                        const i32 BlendMode = static_cast<i32>(JsonFloatOr(Flt, "_BlendMode", -1.0f));
                        if (BlendMode == 1) {
                            Hint.OverrideAlphaMode = true;
                            Hint.AlphaMode = asset::MaterialAlphaMode::Mask;
                            Hint.AlphaCutoff = JsonFloatOr(Flt, "_Cutoff", 0.5f);
                        } else if (BlendMode == 2 || BlendMode == 3) {
                            Hint.OverrideAlphaMode = true;
                            Hint.AlphaMode = asset::MaterialAlphaMode::Blend;
                        }
                        const i32 CullMode = static_cast<i32>(JsonFloatOr(Flt, "_CullMode", -1.0f));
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
    for (usize Idx = 0; Idx < NodeNames.size(); ++Idx) {
        Probe.Joints[Idx].Name = NodeNames[Idx];
    }
    const asset::HumanoidAvatarData Heuristic = asset::BuildHeuristicAvatarFromSkeleton(Probe);

    auto CheckLeftRightPair = [&](asset::HumanoidBoneId LeftBone, asset::HumanoidBoneId RightBone) -> i32 {
        const i32 LIdx = Heuristic.FindJointIndex(LeftBone);
        const i32 RIdx = Heuristic.FindJointIndex(RightBone);
        if (LIdx >= 0 && RIdx >= 0 && std::cmp_less(LIdx, NodeGlobalBindMatrices.size()) &&
            std::cmp_less(RIdx, NodeGlobalBindMatrices.size())) {
            const f32 LeftX = NodeGlobalBindMatrices[static_cast<usize>(LIdx)][3].x;
            const f32 RightX = NodeGlobalBindMatrices[static_cast<usize>(RIdx)][3].x;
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

    std::vector<core::Mat4> BindModelMats;
    asset::ComputeSkeletonBindModelMatrices(UnifiedSkeleton, BindModelMats);

    // Override with explicit VRM 1.0 / 0.x humanoid bone mappings when present.
    bool AnyExplicitVrmBone = false;
    for (usize BoneIdx = 0; BoneIdx < asset::HumanoidBoneCount; ++BoneIdx) {
        const i32 SrcNode = VrmMeta.ExplicitBoneNodeIndices[BoneIdx];
        if (SrcNode < 0) {
            continue;
        }
        if (!AnyExplicitVrmBone) {
            // Clear heuristic guesses first so explicit VRM mapping is authoritative.
            for (asset::HumanoidBoneMapping& Slot : Avatar.Bones) {
                Slot = asset::HumanoidBoneMapping{};
            }
            AnyExplicitVrmBone = true;
        }
        if (const auto FoundJ = NodeToUnifiedJointIndex.find(static_cast<usize>(SrcNode));
            FoundJ != NodeToUnifiedJointIndex.end() && FoundJ->second < UnifiedSkeleton.Joints.size()) {
            const u32 JIdx = FoundJ->second;
            asset::HumanoidBoneMapping& Slot = Avatar.Bones[BoneIdx];
            Slot.JointIndex = static_cast<i32>(JIdx);
            Slot.JointName = UnifiedSkeleton.Joints[JIdx].Name;
            Slot.BindModelRotation = ExtractRotQuat(BindModelMats[JIdx]);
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
        const i32 JIdx = Avatar.FindJointIndex(FootId);
        if (JIdx >= 0 && std::cmp_less(JIdx, BindModelMats.size())) {
            const f32 Y = BindModelMats[static_cast<usize>(JIdx)][3].y;
            MinFootY = HasFoot ? std::min(MinFootY, Y) : Y;
            HasFoot = true;
        }
    }
    const f32 FloorBaseY = std::min(0.0f, MinFootY);
    if (const i32 HipsIdx = Avatar.FindJointIndex(asset::HumanoidBoneId::Hips);
        HipsIdx >= 0 && std::cmp_less(HipsIdx, BindModelMats.size())) {
        Avatar.ReferenceHipsHeightM = std::max(0.15f, BindModelMats[static_cast<usize>(HipsIdx)][3].y - FloorBaseY);
    }
    if (const i32 HeadIdx = Avatar.FindJointIndex(asset::HumanoidBoneId::Head);
        HeadIdx >= 0 && std::cmp_less(HeadIdx, BindModelMats.size())) {
        Avatar.TotalHeightM = std::max(
            Avatar.ReferenceHipsHeightM + 0.30f,
            BindModelMats[static_cast<usize>(HeadIdx)][3].y + 0.18f - FloorBaseY
        );
    }

    // Calibrate T-Pose reference rotations for non-VRM rigs whose bind pose is A-posed!
    // (VRM 1.0 & 0.x specifications mandate T-pose as the glTF rest pose already.)
    if (!VrmMeta.IsVrm0 && !VrmMeta.IsVrm1) {
        asset::CalibrateHumanoidTPoseRotations(BindModelMats, Avatar);
    }

    Avatar.Sockets.clear();
    asset::PopulateDefaultHumanoidSockets(Avatar);

    // Populate Expression -> Morph Target bindings (explicit VRM first, else auto-match by name).
    if (!VrmMeta.Expressions.empty()) {
        for (const VrmRawExpressionHint& RawExp : VrmMeta.Expressions) {
            asset::ExpressionBindingDesc DstExp{};
            DstExp.Preset = RawExp.Preset;
            DstExp.CustomName = RawExp.CustomName;
            DstExp.IsBinary = RawExp.IsBinary;
            for (const VrmRawMorphBind& RawBind : RawExp.MorphBinds) {
                i32 MeshIdx = RawBind.MeshIndex;
                if (MeshIdx < 0 && RawBind.NodeIndex >= 0 && std::cmp_less(RawBind.NodeIndex, NodeToMeshIndex.size())) {
                    MeshIdx = NodeToMeshIndex[static_cast<usize>(RawBind.NodeIndex)];
                }
                if (MeshIdx < 0 || std::cmp_greater_equal(MeshIdx, CookedMeshPaths.size()) ||
                    CookedMeshPaths[static_cast<usize>(MeshIdx)].empty() || RawBind.MorphTargetIndex < 0) {
                    continue;
                }
                if (std::cmp_less(MeshIdx, CookedMeshMorphNames.size()) &&
                    !CookedMeshMorphNames[static_cast<usize>(MeshIdx)].empty() &&
                    std::cmp_greater_equal(
                        RawBind.MorphTargetIndex,
                        CookedMeshMorphNames[static_cast<usize>(MeshIdx)].size()
                    )) {
                    continue;
                }
                asset::MorphTargetBindDesc Bind{};
                Bind.MeshLogicalPath = CookedMeshPaths[static_cast<usize>(MeshIdx)];
                Bind.MorphTargetIndex = RawBind.MorphTargetIndex;
                Bind.WeightScale = RawBind.WeightScale;
                if (std::cmp_less(MeshIdx, CookedMeshMorphNames.size()) &&
                    std::cmp_less(RawBind.MorphTargetIndex, CookedMeshMorphNames[static_cast<usize>(MeshIdx)].size())) {
                    Bind.MorphTargetName =
                        CookedMeshMorphNames[static_cast<usize>(MeshIdx)][static_cast<usize>(RawBind.MorphTargetIndex)];
                }
                DstExp.MorphBinds.push_back(std::move(Bind));
            }
            if (!DstExp.MorphBinds.empty() || DstExp.Preset == asset::ExpressionPresetId::Neutral) {
                Avatar.Expressions.push_back(std::move(DstExp));
            }
        }
    } else {
        // Auto-bind standard morph target names on plain glTF/GLB humanoids (e.g.
        // ARKit/RPM/custom).
        for (usize MeshIdx = 0; MeshIdx < std::min(CookedMeshPaths.size(), CookedMeshMorphNames.size()); ++MeshIdx) {
            if (CookedMeshPaths[MeshIdx].empty()) {
                continue;
            }
            const auto& Names = CookedMeshMorphNames[MeshIdx];
            for (usize MorphIdx = 0; MorphIdx < Names.size(); ++MorphIdx) {
                const asset::ExpressionPresetId Preset = MatchCommonMorphNameToPreset(Names[MorphIdx]);
                if (Preset == asset::ExpressionPresetId::Invalid) {
                    continue;
                }
                asset::ExpressionBindingDesc* Found = nullptr;
                for (asset::ExpressionBindingDesc& Existing : Avatar.Expressions) {
                    if (Existing.Preset == Preset) {
                        Found = &Existing;
                        break;
                    }
                }
                if (Found == nullptr) {
                    Avatar.Expressions.push_back(
                        asset::ExpressionBindingDesc{
                            .Preset = Preset,
                            .CustomName = std::string(asset::ExpressionPresetIdToString(Preset)),
                        }
                    );
                    Found = &Avatar.Expressions.back();
                }
                Found->MorphBinds.push_back(
                    asset::MorphTargetBindDesc{
                        .MeshLogicalPath = CookedMeshPaths[MeshIdx],
                        .MorphTargetName = Names[MorphIdx],
                        .MorphTargetIndex = static_cast<i32>(MorphIdx),
                        .WeightScale = 1.0f,
                    }
                );
            }
        }

        // MPFB2 / ARKit 52 blendshapes provide split eyeBlinkLeft + eyeBlinkRight rather than a
        // single combined Blink target; synthesize ExpressionPresetId::Blink so runtime auto-blink
        // and Blink sliders close both eyelids together!
        if (Avatar.FindExpressionPreset(asset::ExpressionPresetId::Blink) == nullptr) {
            const asset::ExpressionBindingDesc* BlinkL =
                Avatar.FindExpressionPreset(asset::ExpressionPresetId::BlinkLeft);
            const asset::ExpressionBindingDesc* BlinkR =
                Avatar.FindExpressionPreset(asset::ExpressionPresetId::BlinkRight);
            if (BlinkL != nullptr || BlinkR != nullptr) {
                asset::ExpressionBindingDesc CombinedBlink{};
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
