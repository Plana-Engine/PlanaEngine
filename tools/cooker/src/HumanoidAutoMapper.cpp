#include "plana/cooker/HumanoidAutoMapper.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"

namespace plana::cooker {

namespace {

asset::ExpressionPresetId MatchCommonMorphNameToPreset(std::string_view MorphName) {
    const std::string Clean = core::ToLowerAsciiLettersAndDigits(MorphName);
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

namespace {

core::Result<core::Json> ParseGltfJsonObject(std::string_view Text) {
    std::string ParseError;
    std::optional<core::Json> Parsed = core::Json::Parse(Text, &ParseError);
    if (!Parsed) {
        return core::Fail(core::ErrorCode::InvalidData, "the glTF JSON does not parse: " + ParseError);
    }
    if (!Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "the glTF JSON is not an object");
    }
    return std::move(*Parsed);
}

}  // namespace

core::Result<core::Json> ExtractRawGltfJsonFromFile(const std::filesystem::path& FilePath) {
    std::ifstream In(FilePath, std::ios::binary | std::ios::ate);
    if (!In.is_open()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' cannot be opened", FilePath.string()));
    }
    const std::streamsize FileLength = In.tellg();
    if (FileLength <= 0) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is empty", FilePath.string()));
    }
    In.seekg(0, std::ios::beg);

    if (FileLength >= 20) {
        std::array<u32, 5> GlbHdr{};
        In.read(reinterpret_cast<char*>(GlbHdr.data()), sizeof(GlbHdr));
        if (In.good() && GlbHdr[0] == 0x46546C67u && GlbHdr[1] == 2u && GlbHdr[4] == 0x4E4F534Au) {
            const u32 JsonChunkBytes = GlbHdr[3];
            std::string JsonString(JsonChunkBytes, '\0');
            if (static_cast<u64>(JsonChunkBytes) + 20u > static_cast<u64>(FileLength) ||
                !In.read(JsonString.data(), static_cast<std::streamsize>(JsonChunkBytes))) {
                return core::Fail(core::ErrorCode::InvalidData, "the GLB JSON chunk runs past the end of the file");
            }
            return ParseGltfJsonObject(JsonString);
        }
        In.seekg(0, std::ios::beg);
    }

    std::string Text(static_cast<usize>(FileLength), '\0');
    if (!In.read(Text.data(), FileLength)) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", FilePath.string()));
    }
    return ParseGltfJsonObject(Text);
}

namespace {

// glTF `meshes[]`: morph target names (mesh or first primitive `extras.targetNames`) and default weights.
struct GltfMeshMorphs {
    usize TargetCount = 0;
    std::vector<std::string> TargetNames;
    std::optional<std::vector<f32>> Weights;
};

void ReadExtrasTargetNames(core::JsonObjectReader& Reader, std::vector<std::string>& InOutNames) {
    Reader.ReadObject("extras", [&InOutNames](core::JsonObjectReader& Extras) {
        Extras.Read("targetNames", InOutNames);
    });
}

void ReadGltfMeshMorphs(core::JsonObjectReader& Reader, GltfMeshMorphs& Out) {
    ReadExtrasTargetNames(Reader, Out.TargetNames);
    struct Primitive {
        usize TargetCount = 0;
        std::vector<std::string> TargetNames;
    };
    std::vector<Primitive> Primitives;
    Reader.ReadArray("primitives", Primitives, [](core::JsonObjectReader& PrimitiveReader, Primitive& Parsed) {
        if (const core::Json* Targets = PrimitiveReader.Find("targets"); Targets != nullptr && Targets->IsArray()) {
            Parsed.TargetCount = Targets->Size();
        }
        ReadExtrasTargetNames(PrimitiveReader, Parsed.TargetNames);
    });
    Reader.Read("weights", Out.Weights);
    for (Primitive& Parsed : Primitives) {
        Out.TargetCount = std::max(Out.TargetCount, Parsed.TargetCount);
        if (Out.TargetNames.empty()) {
            Out.TargetNames = std::move(Parsed.TargetNames);
        }
    }
    Out.TargetCount = std::max(Out.TargetCount, Out.TargetNames.size());
}

void ApplyMeshMorphs(std::span<const GltfMeshMorphs> Meshes, VrmExtractedMetadata& Meta) {
    Meta.MeshMorphTargetNames.resize(Meshes.size());
    Meta.MeshDefaultMorphWeights.resize(Meshes.size());
    for (usize MeshIndex = 0; MeshIndex < Meshes.size(); ++MeshIndex) {
        const GltfMeshMorphs& Mesh = Meshes[MeshIndex];
        std::vector<std::string>& Names = Meta.MeshMorphTargetNames[MeshIndex];
        Names.resize(Mesh.TargetCount);
        for (usize TargetIndex = 0; TargetIndex < Mesh.TargetCount; ++TargetIndex) {
            Names[TargetIndex] = TargetIndex < Mesh.TargetNames.size() ? Mesh.TargetNames[TargetIndex]
                                                                       : "morph_" + std::to_string(TargetIndex);
        }
        if (Mesh.Weights) {
            std::vector<f32>& Weights = Meta.MeshDefaultMorphWeights[MeshIndex];
            Weights.assign(Mesh.TargetCount, 0.0f);
            std::copy_n(Mesh.Weights->begin(), std::min(Mesh.TargetCount, Mesh.Weights->size()), Weights.begin());
        }
    }
}

[[nodiscard]] f32 Luminance(const core::Vec3& Color) noexcept {
    return 0.2126f * Color.x + 0.7152f * Color.y + 0.0722f * Color.z;
}

void SetShadeColor(VrmMaterialHint& Hint, const core::Vec3& LinearColor) {
    Hint.HasShadeColor = true;
    Hint.ShadeColor = {LinearColor.x, LinearColor.y, LinearColor.z};
    Hint.CustomParams[2] = Luminance(LinearColor);
}

// glTF `materials[].extensions.VRMC_materials_mtoon` (VRM 1.0).
void ReadVrm1MaterialHint(core::JsonObjectReader& Reader, VrmMaterialHint& Out) {
    Reader.ReadObject("extensions", [&Out](core::JsonObjectReader& Extensions) {
        Extensions.ReadObject("VRMC_materials_mtoon", [&Out](core::JsonObjectReader& Mtoon) {
            Out.IsMToon = true;
            Out.CustomParams[1] = 0.9f;
            Mtoon.Read("shadingShiftFactor", Out.CustomParams[0]);
            Mtoon.Read("shadingToonyFactor", Out.CustomParams[1]);
            std::optional<core::Vec3> ShadeColor;
            Mtoon.Read("shadeColorFactor", ShadeColor);
            if (ShadeColor) {
                SetShadeColor(Out, *ShadeColor);
            }
            Mtoon.ReadObject("shadeMultiplyTexture", [&Out](core::JsonObjectReader& Texture) {
                Texture.Read("index", Out.ShadeMultiplyTextureIndex);
            });
        });
    });
}

VrmRawMorphBind ReadVrm1MorphBind(core::JsonObjectReader& Reader) {
    VrmRawMorphBind Bind{};
    Reader.Read("node", Bind.NodeIndex);
    Reader.Read("index", Bind.MorphTargetIndex);
    Reader.Read("weight", Bind.WeightScale);
    return Bind;
}

void ReadVrm1ExpressionGroup(core::JsonObjectReader& Group, bool IsCustom, VrmExtractedMetadata& Meta) {
    for (const std::string& Name : Group.Keys()) {
        VrmRawExpressionHint Hint{};
        Hint.Preset = IsCustom ? asset::ExpressionPresetId::Invalid : asset::ParseExpressionPresetId(Name);
        Hint.CustomName = Name;
        Group.ReadObject(Name, [&Hint](core::JsonObjectReader& Expression) {
            Expression.Read("isBinary", Hint.IsBinary);
            std::vector<VrmRawMorphBind> Binds;
            Expression.ReadArray("morphTargetBinds", Binds, [](core::JsonObjectReader& Bind, VrmRawMorphBind& Parsed) {
                Parsed = ReadVrm1MorphBind(Bind);
            });
            for (const VrmRawMorphBind& Bind : Binds) {
                if (Bind.NodeIndex >= 0 && Bind.MorphTargetIndex >= 0) {
                    Hint.MorphBinds.push_back(Bind);
                }
            }
        });
        if (!Hint.MorphBinds.empty() || Hint.Preset == asset::ExpressionPresetId::Neutral) {
            Meta.Expressions.push_back(std::move(Hint));
        }
    }
}

// `extensions.VRMC_vrm` (VRM 1.0): humanoid bone nodes and expressions.
void ReadVrm1(core::JsonObjectReader& Reader, VrmExtractedMetadata& Meta) {
    Meta.IsVrm1 = true;
    Reader.ReadObject("humanoid", [&Meta](core::JsonObjectReader& Humanoid) {
        Humanoid.ReadObject("humanBones", [&Meta](core::JsonObjectReader& Bones) {
            for (const std::string& BoneKey : Bones.Keys()) {
                const asset::HumanoidBoneId BoneId = asset::ParseHumanoidBoneId(BoneKey);
                if (BoneId == asset::HumanoidBoneId::Invalid) {
                    continue;
                }
                Bones.ReadObject(BoneKey, [&Meta, BoneId](core::JsonObjectReader& Bone) {
                    Bone.Read("node", Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)]);
                });
            }
        });
    });
    Reader.ReadObject("expressions", [&Meta](core::JsonObjectReader& Expressions) {
        Expressions.ReadObject("preset", [&Meta](core::JsonObjectReader& Group) {
            ReadVrm1ExpressionGroup(Group, false, Meta);
        });
        Expressions.ReadObject("custom", [&Meta](core::JsonObjectReader& Group) {
            ReadVrm1ExpressionGroup(Group, true, Meta);
        });
    });
}

void ReadVrm0BlendShapeGroup(core::JsonObjectReader& Reader, VrmRawExpressionHint& Out) {
    std::string PresetName;
    Reader.Read("presetName", PresetName);
    Out.CustomName = PresetName;
    Reader.Read("name", Out.CustomName);
    Out.Preset = asset::ParseExpressionPresetId(PresetName);
    if (Out.Preset == asset::ExpressionPresetId::Invalid) {
        Out.Preset = asset::ParseExpressionPresetId(Out.CustomName);
    }
    Reader.Read("isBinary", Out.IsBinary);
    std::vector<VrmRawMorphBind> Binds;
    Reader.ReadArray("binds", Binds, [](core::JsonObjectReader& Bind, VrmRawMorphBind& Parsed) {
        Bind.Read("mesh", Parsed.MeshIndex);
        Bind.Read("index", Parsed.MorphTargetIndex);
        // VRM 0.x stores the weight as a 0..100 percentage.
        Parsed.WeightScale = 100.0f;
        Bind.Read("weight", Parsed.WeightScale);
        Parsed.WeightScale *= 0.01f;
    });
    for (const VrmRawMorphBind& Bind : Binds) {
        if (Bind.MeshIndex >= 0 && Bind.MorphTargetIndex >= 0) {
            Out.MorphBinds.push_back(Bind);
        }
    }
}

// The light angle at which an MToon material turns from shade to lit, with the defaults of the VRM 0.x shader.
struct Vrm0ShadeStep {
    f32 ShadeShift = 0.0f;
    f32 ShadeToony = 0.9f;
};

// VRM 0.x stores where the step begins, so a lower shift is lit more; the engine reads the VRM 1.0 meaning, where a
// higher shift is lit more. Same formula as UniVRM's MToon10Migrator.
void StoreAsVrm1ShadeStep(const Vrm0ShadeStep& Source, VrmMaterialHint& Hint) {
    const f32 FullyShaded = Source.ShadeShift;
    const f32 FullyLit = std::lerp(1.0f, Source.ShadeShift, Source.ShadeToony);
    Hint.CustomParams[0] = std::clamp(-(FullyLit + FullyShaded) * 0.5f, -1.0f, 1.0f);
    Hint.CustomParams[1] = std::clamp((2.0f - (FullyLit - FullyShaded)) * 0.5f, 0.0f, 1.0f);
}

// `extensions.VRM.materialProperties[]` (VRM 0.x MToon); only entries whose shader names MToon change the hint.
void ReadVrm0MaterialProperty(core::JsonObjectReader& Reader, VrmMaterialHint& Hint) {
    std::string Shader;
    Reader.Read("shader", Shader);
    if (Shader.find("MToon") == std::string::npos) {
        return;
    }
    Hint.IsMToon = true;
    Vrm0ShadeStep ShadeStep{};
    Reader.ReadObject("floatProperties", [&Hint, &ShadeStep](core::JsonObjectReader& Float) {
        Float.Read("_ShadeShift", ShadeStep.ShadeShift);
        Float.Read("_ShadeToony", ShadeStep.ShadeToony);
        f32 BlendMode = -1.0f;
        Float.Read("_BlendMode", BlendMode);
        if (static_cast<i32>(BlendMode) == 1) {
            Hint.OverrideAlphaMode = true;
            Hint.AlphaMode = asset::MaterialAlphaMode::Mask;
            Hint.AlphaCutoff = 0.5f;
            Float.Read("_Cutoff", Hint.AlphaCutoff);
        } else if (static_cast<i32>(BlendMode) == 2 || static_cast<i32>(BlendMode) == 3) {
            Hint.OverrideAlphaMode = true;
            Hint.AlphaMode = asset::MaterialAlphaMode::Blend;
        }
        f32 CullMode = -1.0f;
        Float.Read("_CullMode", CullMode);
        if (static_cast<i32>(CullMode) >= 0) {
            Hint.OverrideDoubleSided = true;
            Hint.DoubleSided = static_cast<i32>(CullMode) == 0;
        }
    });
    StoreAsVrm1ShadeStep(ShadeStep, Hint);
    Reader.ReadObject("vectorProperties", [&Hint](core::JsonObjectReader& Vector) {
        std::vector<f32> Shade;
        Vector.Read("_ShadeColor", Shade);
        if (Shade.size() >= 3u) {
            // VRM 0.x MToon colors are authored in sRGB (gamma) space.
            const auto SrgbToLinear = [](f32 Value) {
                return std::pow(std::clamp(Value, 0.0f, 1.0f), 2.2f);
            };
            SetShadeColor(Hint, core::Vec3{SrgbToLinear(Shade[0]), SrgbToLinear(Shade[1]), SrgbToLinear(Shade[2])});
        }
    });
    Reader.ReadObject("textureProperties", [&Hint](core::JsonObjectReader& Texture) {
        Texture.Read("_ShadeTexture", Hint.ShadeMultiplyTextureIndex);
    });
}

// `extensions.VRM` (VRM 0.x): humanoid bone nodes, blend shape groups and MToon material properties.
void ReadVrm0(core::JsonObjectReader& Reader, VrmExtractedMetadata& Meta) {
    Meta.IsVrm0 = true;
    Reader.ReadObject("humanoid", [&Meta](core::JsonObjectReader& Humanoid) {
        struct Vrm0Bone {
            std::string Bone;
            i32 NodeIndex = -1;
        };
        std::vector<Vrm0Bone> Bones;
        Humanoid.ReadArray("humanBones", Bones, [](core::JsonObjectReader& BoneReader, Vrm0Bone& Parsed) {
            BoneReader.Read("bone", Parsed.Bone);
            BoneReader.Read("node", Parsed.NodeIndex);
        });
        for (const Vrm0Bone& Bone : Bones) {
            const asset::HumanoidBoneId BoneId = asset::ParseVrm0HumanoidBoneId(Bone.Bone);
            if (BoneId != asset::HumanoidBoneId::Invalid && Bone.NodeIndex >= 0) {
                Meta.ExplicitBoneNodeIndices[static_cast<usize>(BoneId)] = Bone.NodeIndex;
            }
        }
    });
    Reader.ReadObject("blendShapeMaster", [&Meta](core::JsonObjectReader& Master) {
        std::vector<VrmRawExpressionHint> Groups;
        Master.ReadArray("blendShapeGroups", Groups, ReadVrm0BlendShapeGroup);
        for (VrmRawExpressionHint& Group : Groups) {
            if (!Group.MorphBinds.empty()) {
                Meta.Expressions.push_back(std::move(Group));
            }
        }
    });
    // Material properties line up with glTF materials[]; extra entries are ignored. A VRM 0.x MToon entry
    // replaces the hint read from the glTF material.
    std::vector<VrmMaterialHint> Properties;
    Reader.ReadArray("materialProperties", Properties, ReadVrm0MaterialProperty);
    const usize Count = std::min(Meta.MaterialHints.size(), Properties.size());
    for (usize MaterialIndex = 0; MaterialIndex < Count; ++MaterialIndex) {
        if (Properties[MaterialIndex].IsMToon) {
            Meta.MaterialHints[MaterialIndex] = Properties[MaterialIndex];
        }
    }
}

}  // namespace

core::Result<VrmExtractedMetadata> ExtractVrmAndMorphMetadata(const core::Json& RawGltfJson) {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    core::JsonObjectReader Gltf(RawGltfJson, "", core::JsonObjectReader::UnknownKeys::Allow);
    VrmExtractedMetadata Meta;
    std::vector<GltfMeshMorphs> Meshes;
    Gltf.ReadArray("meshes", Meshes, ReadGltfMeshMorphs);
    ApplyMeshMorphs(Meshes, Meta);
    Gltf.ReadArray("materials", Meta.MaterialHints, ReadVrm1MaterialHint);
    Gltf.ReadObject("extensions", [&Meta](core::JsonObjectReader& Extensions) {
        if (Extensions.Has("VRMC_vrm")) {
            Extensions.ReadObject("VRMC_vrm", [&Meta](core::JsonObjectReader& Vrm) {
                ReadVrm1(Vrm, Meta);
            });
            return;
        }
        Extensions.ReadObject("VRM", [&Meta](core::JsonObjectReader& Vrm) {
            ReadVrm0(Vrm, Meta);
        });
    });
    if (core::Result<void> Read = Gltf.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Meta;
}

namespace {

[[nodiscard]] core::Result<void> ApplyBoneOverrides(
    std::span<const HumanoidBoneOverride> BoneOverrides,
    const asset::SkeletonAssetData& Skeleton,
    std::span<const core::Mat4> BindModelMatrices,
    asset::HumanoidAvatarData& Avatar
) {
    for (const HumanoidBoneOverride& Override : BoneOverrides) {
        asset::HumanoidBoneMapping& Slot = Avatar.Bones[static_cast<usize>(Override.Bone)];
        Slot = asset::HumanoidBoneMapping{};
        if (Override.JointName.empty()) {
            continue;
        }
        const i32 Joint = Skeleton.FindJointIndexByName(Override.JointName);
        if (Joint < 0) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "humanoid_bones.{} names '{}', which is not a bone of the model",
                    asset::HumanoidBoneIdToVrmName(Override.Bone),
                    Override.JointName
                )
            );
        }
        for (asset::HumanoidBoneMapping& Other : Avatar.Bones) {
            if (Other.JointIndex == Joint) {
                Other = asset::HumanoidBoneMapping{};
            }
        }
        Slot.JointIndex = Joint;
        Slot.JointName = Override.JointName;
        Slot.BindModelRotation = core::ExtractRotation(BindModelMatrices[static_cast<usize>(Joint)]);
    }
    if (!BoneOverrides.empty()) {
        for (asset::HumanoidBoneMapping& Slot : Avatar.Bones) {
            Slot.TPoseModelRotation = Slot.BindModelRotation;
        }
    }
    return {};
}

}  // namespace

bool HumanoidFacesNegativeZ(
    const VrmExtractedMetadata& VrmMeta,
    std::span<const HumanoidBoneOverride> BoneOverrides,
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

    asset::SkeletonAssetData Probe{};
    Probe.Joints.resize(NodeNames.size());
    for (usize Index = 0; Index < NodeNames.size(); ++Index) {
        Probe.Joints[Index].Name = NodeNames[Index];
    }
    asset::HumanoidAvatarData Heuristic = asset::BuildHeuristicAvatarFromSkeleton(Probe);
    if (!ApplyBoneOverrides(BoneOverrides, Probe, NodeGlobalBindMatrices, Heuristic)) {
        return false;  // BuildCookedHumanoidAvatar reports the wrong name.
    }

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

void MapExplicitVrmBones(
    const asset::SkeletonAssetData& Skeleton,
    const VrmExtractedMetadata& VrmMeta,
    const std::unordered_map<usize, u32>& NodeToJointIndex,
    std::span<const core::Mat4> BindModelMatrices,
    asset::HumanoidAvatarData& Avatar
) {
    const bool HasExplicitBone = std::ranges::any_of(VrmMeta.ExplicitBoneNodeIndices, [](i32 Node) {
        return Node >= 0;
    });
    if (!HasExplicitBone) {
        return;
    }
    for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
        asset::HumanoidBoneMapping& Slot = Avatar.Bones[BoneIndex];
        Slot = asset::HumanoidBoneMapping{};
        const i32 Node = VrmMeta.ExplicitBoneNodeIndices[BoneIndex];
        const auto Found = Node >= 0 ? NodeToJointIndex.find(static_cast<usize>(Node)) : NodeToJointIndex.end();
        if (Found == NodeToJointIndex.end() || Found->second >= Skeleton.Joints.size()) {
            continue;
        }
        Slot.JointIndex = static_cast<i32>(Found->second);
        Slot.JointName = Skeleton.Joints[Found->second].Name;
        Slot.BindModelRotation = core::ExtractRotation(BindModelMatrices[Found->second]);
        Slot.TPoseModelRotation = Slot.BindModelRotation;
    }
}

[[nodiscard]] std::optional<f32> FindBoneHeight(
    const asset::HumanoidAvatarData& Avatar,
    asset::HumanoidBoneId Bone,
    std::span<const core::Mat4> BindModelMatrices
) {
    const i32 Joint = Avatar.FindJointIndex(Bone);
    if (Joint < 0 || std::cmp_greater_equal(Joint, BindModelMatrices.size())) {
        return std::nullopt;
    }
    return BindModelMatrices[static_cast<usize>(Joint)][3].y;
}

void MeasureBodyHeights(std::span<const core::Mat4> BindModelMatrices, asset::HumanoidAvatarData& Avatar) {
    f32 FloorY = 0.0f;
    for (const asset::HumanoidBoneId FootBone :
         {asset::HumanoidBoneId::LeftToes,
          asset::HumanoidBoneId::RightToes,
          asset::HumanoidBoneId::LeftFoot,
          asset::HumanoidBoneId::RightFoot}) {
        FloorY = std::min(FloorY, FindBoneHeight(Avatar, FootBone, BindModelMatrices).value_or(FloorY));
    }
    if (const std::optional<f32> HipsY = FindBoneHeight(Avatar, asset::HumanoidBoneId::Hips, BindModelMatrices)) {
        Avatar.ReferenceHipsHeightM = std::max(0.15f, *HipsY - FloorY);
    }
    if (const std::optional<f32> HeadY = FindBoneHeight(Avatar, asset::HumanoidBoneId::Head, BindModelMatrices)) {
        Avatar.TotalHeightM = std::max(Avatar.ReferenceHipsHeightM + 0.30f, *HeadY + 0.18f - FloorY);
    }
}

[[nodiscard]] std::optional<asset::MorphTargetBindDescription> CookMorphBind(
    const VrmRawMorphBind& Raw,
    std::span<const std::string> CookedMeshPaths,
    std::span<const i32> NodeToMeshIndex,
    std::span<const std::vector<std::string>> CookedMeshMorphNames
) {
    i32 RawMesh = Raw.MeshIndex;
    if (RawMesh < 0 && Raw.NodeIndex >= 0 && std::cmp_less(Raw.NodeIndex, NodeToMeshIndex.size())) {
        RawMesh = NodeToMeshIndex[static_cast<usize>(Raw.NodeIndex)];
    }
    if (RawMesh < 0 || std::cmp_greater_equal(RawMesh, CookedMeshPaths.size()) || Raw.MorphTargetIndex < 0) {
        return std::nullopt;
    }
    const auto Mesh = static_cast<usize>(RawMesh);
    if (CookedMeshPaths[Mesh].empty()) {
        return std::nullopt;
    }
    asset::MorphTargetBindDescription Bind{};
    Bind.MeshLogicalPath = CookedMeshPaths[Mesh];
    Bind.MorphTargetIndex = Raw.MorphTargetIndex;
    Bind.WeightScale = Raw.WeightScale;
    if (Mesh < CookedMeshMorphNames.size() && !CookedMeshMorphNames[Mesh].empty()) {
        const std::vector<std::string>& MorphNames = CookedMeshMorphNames[Mesh];
        if (std::cmp_greater_equal(Raw.MorphTargetIndex, MorphNames.size())) {
            return std::nullopt;
        }
        Bind.MorphTargetName = MorphNames[static_cast<usize>(Raw.MorphTargetIndex)];
    }
    return Bind;
}

void BindVrmExpressions(
    const VrmExtractedMetadata& VrmMeta,
    std::span<const std::string> CookedMeshPaths,
    std::span<const i32> NodeToMeshIndex,
    std::span<const std::vector<std::string>> CookedMeshMorphNames,
    asset::HumanoidAvatarData& Avatar
) {
    for (const VrmRawExpressionHint& Raw : VrmMeta.Expressions) {
        asset::ExpressionBindingDescription Expression{};
        Expression.Preset = Raw.Preset;
        Expression.CustomName = Raw.CustomName;
        Expression.IsBinary = Raw.IsBinary;
        for (const VrmRawMorphBind& RawBind : Raw.MorphBinds) {
            if (std::optional<asset::MorphTargetBindDescription> Bind =
                    CookMorphBind(RawBind, CookedMeshPaths, NodeToMeshIndex, CookedMeshMorphNames)) {
                Expression.MorphBinds.push_back(std::move(*Bind));
            }
        }
        if (!Expression.MorphBinds.empty() || Expression.Preset == asset::ExpressionPresetId::Neutral) {
            Avatar.Expressions.push_back(std::move(Expression));
        }
    }
}

[[nodiscard]] asset::ExpressionBindingDescription& GetOrAddExpression(
    asset::HumanoidAvatarData& Avatar,
    asset::ExpressionPresetId Preset
) {
    const auto Found = std::ranges::find(Avatar.Expressions, Preset, &asset::ExpressionBindingDescription::Preset);
    if (Found != Avatar.Expressions.end()) {
        return *Found;
    }
    return Avatar.Expressions.emplace_back(
        asset::ExpressionBindingDescription{
            .Preset = Preset,
            .CustomName = std::string(asset::ExpressionPresetIdToString(Preset)),
        }
    );
}

void BindExpressionsByMorphName(
    std::span<const std::string> CookedMeshPaths,
    std::span<const std::vector<std::string>> CookedMeshMorphNames,
    asset::HumanoidAvatarData& Avatar
) {
    for (usize Mesh = 0; Mesh < std::min(CookedMeshPaths.size(), CookedMeshMorphNames.size()); ++Mesh) {
        if (CookedMeshPaths[Mesh].empty()) {
            continue;
        }
        const std::vector<std::string>& MorphNames = CookedMeshMorphNames[Mesh];
        for (usize Morph = 0; Morph < MorphNames.size(); ++Morph) {
            const asset::ExpressionPresetId Preset = MatchCommonMorphNameToPreset(MorphNames[Morph]);
            if (Preset == asset::ExpressionPresetId::Invalid) {
                continue;
            }
            GetOrAddExpression(Avatar, Preset)
                .MorphBinds.push_back(
                    asset::MorphTargetBindDescription{
                        .MeshLogicalPath = CookedMeshPaths[Mesh],
                        .MorphTargetName = MorphNames[Morph],
                        .MorphTargetIndex = static_cast<i32>(Morph),
                        .WeightScale = 1.0f,
                    }
                );
        }
    }
    SynthesizeCombinedBlink(Avatar);
}

}  // namespace

core::Result<asset::HumanoidAvatarData> BuildCookedHumanoidAvatar(
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const VrmExtractedMetadata& VrmMeta,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    std::span<const std::string> CookedMeshPaths,
    std::span<const i32> NodeToMeshIndex,
    std::span<const std::vector<std::string>> CookedMeshMorphNames,
    bool TurnedToEngineForward,
    std::span<const HumanoidBoneOverride> BoneOverrides
) {
    asset::HumanoidAvatarData Avatar = asset::BuildHeuristicAvatarFromSkeleton(UnifiedSkeleton);
    Avatar.SkeletonLogicalPath = UnifiedSkeleton.LogicalPath;
    Avatar.TurnedToEngineForward = TurnedToEngineForward;

    std::vector<core::Mat4> BindModelMatrices;
    asset::ComputeSkeletonBindModelMatrices(UnifiedSkeleton, BindModelMatrices);
    MapExplicitVrmBones(UnifiedSkeleton, VrmMeta, NodeToUnifiedJointIndex, BindModelMatrices, Avatar);
    if (core::Result<void> Applied = ApplyBoneOverrides(BoneOverrides, UnifiedSkeleton, BindModelMatrices, Avatar);
        !Applied) {
        return core::Fail(std::move(Applied).error());
    }
    MeasureBodyHeights(BindModelMatrices, Avatar);

    const bool BindPoseIsTPose = VrmMeta.IsVrm0 || VrmMeta.IsVrm1;
    if (!BindPoseIsTPose) {
        asset::CalibrateHumanoidTPoseRotations(BindModelMatrices, Avatar);
    }

    Avatar.Sockets.clear();
    asset::PopulateDefaultHumanoidSockets(Avatar);

    if (VrmMeta.Expressions.empty()) {
        BindExpressionsByMorphName(CookedMeshPaths, CookedMeshMorphNames, Avatar);
    } else {
        BindVrmExpressions(VrmMeta, CookedMeshPaths, NodeToMeshIndex, CookedMeshMorphNames, Avatar);
    }
    return Avatar;
}

}  // namespace plana::cooker
