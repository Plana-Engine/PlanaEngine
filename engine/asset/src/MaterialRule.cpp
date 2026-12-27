#include "plana/asset/MaterialRule.h"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::asset {

namespace {

std::vector<std::string_view> CollectRuleFieldKeys() {
    std::vector<std::string_view> Keys;
    for (const core::FieldDescriptor& Field : MaterialLook::DescribeType().Fields) {
        Keys.emplace_back(Field.Name);
    }
    return Keys;
}

// Rule files may write a name in any case ("Toon").
void ReadLookEnum(
    core::JsonObjectReader& Reader,
    const core::FieldDescriptor& Field,
    const core::Json& Value,
    MaterialLook& Look
) {
    const std::string* const Text = Value.AsString();
    std::string KnownNames;
    for (usize Index = 0; Index < Field.EnumOptions.size(); ++Index) {
        const std::string& KnownName = Field.EnumOptions[Index].Name;
        if (Text != nullptr && core::ToLowerAscii(*Text) == core::ToLowerAscii(KnownName)) {
            if (const core::Result<void> Written = Field.WriteJson(&Look, core::Json(KnownName)); !Written) {
                Reader.Fail(Field.Name, Written.error().Message);
            }
            return;
        }
        const std::string_view Separator = Index == 0u ? "" : Index + 1u < Field.EnumOptions.size() ? ", " : " or ";
        KnownNames += std::format("{}{}", Separator, KnownName);
    }
    Reader.Fail(Field.Name, "must be " + KnownNames);
}

// A shorter list changes only its first numbers. A base or emissive color is always written whole.
void ReadLookField(core::JsonObjectReader& Reader, const core::FieldDescriptor& Field, MaterialLook& Look) {
    const core::Json* const Value = Reader.Take(Field.Name);
    if (Value == nullptr) {
        return;
    }
    if (!Field.EnumOptions.empty()) {
        ReadLookEnum(Reader, Field, *Value, Look);
        return;
    }
    core::Json Whole = *Value;
    if (Whole.IsArray()) {
        const core::Json Current = Field.ReadJson(&Look, core::FieldFilter::All);
        const usize MinCount = Field.Name == "BaseColor" || Field.Name == "EmissiveNits" ? 3u : 1u;
        if (Whole.Size() < MinCount || Whole.Size() > Current.Size()) {
            Reader.Fail(Field.Name, std::format("must have {} to {} numbers", MinCount, Current.Size()));
            return;
        }
        for (usize Index = Whole.Size(); Index < Current.Size(); ++Index) {
            Whole.PushBack(Current[Index]);
        }
    }
    if (const core::Result<void> Written = Field.WriteJson(&Look, Whole); !Written) {
        Reader.Fail(Field.Name, Written.error().Message);
    }
}

void CheckLook(core::JsonObjectReader& Reader, const MaterialLook& Look) {
    if (Reader.Has("Ior") && Look.Ior != 0.0f && !(Look.Ior >= 1.0f)) {
        Reader.Fail("Ior", "must be 0 or at least 1");
    }
    if (Reader.Has("DetailUvScale") && !(Look.DetailUvScale > 0.0f)) {
        Reader.Fail("DetailUvScale", "must be greater than 0");
    }
    if (Look.ReliefDepthM > 0.0f &&
        (Look.AlphaMode != MaterialAlphaMode::Opaque || Look.ShadingModel != ShadingModelId::LitPbr)) {
        Reader.Fail(
            "ReliefDepthM",
            "needs ShadingModel LitPbr and AlphaMode Opaque, because the albedo's alpha is the height"
        );
    }
}

void WriteMaterialLook(const MaterialLook& Look, MaterialBinaryDescription& Out) {
    const auto ToArray4 = [](const core::Vec4& Value) {
        return std::array<f32, 4>{Value.x, Value.y, Value.z, Value.w};
    };
    const auto SetFlag = [&Out](u32 Flag, bool Enabled) {
        Out.ToonFlags = Enabled ? (Out.ToonFlags | Flag) : (Out.ToonFlags & ~Flag);
    };
    Out.ShadingModel = Look.ShadingModel;
    Out.PartRole = Look.Role;
    Out.BaseColorFactor = ToArray4(Look.BaseColor);
    Out.EmissiveNits = {Look.EmissiveNits.x, Look.EmissiveNits.y, Look.EmissiveNits.z};
    Out.MetallicFactor = Look.Metallic;
    Out.RoughnessFactor = Look.Roughness;
    Out.NormalScale = Look.NormalScale;
    Out.OcclusionStrength = Look.OcclusionStrength;
    Out.AlphaMode = Look.AlphaMode;
    Out.AlphaCutoff = Look.AlphaCutoff;
    Out.DoubleSided = Look.DoubleSided ? 1u : 0u;
    SetFlag(MaterialToonFlags::DisableOutline, !Look.Outline);
    SetFlag(MaterialToonFlags::DisableSeeThrough, !Look.SeeThrough);
    SetFlag(MaterialToonFlags::EyeParallax, Look.EyeParallax);
    SetFlag(MaterialToonFlags::FabricSheen, Look.FabricSheen);
    SetFlag(MaterialToonFlags::FaceFeatureMap, Look.FaceFeatureMap);
    SetFlag(MaterialToonFlags::PaintedEyeHighlights, Look.PaintedEyeHighlights);
    Out.CustomParams = ToArray4(Look.CustomParams);
    Out.ShadingShift = Look.ShadingShift;
    Out.ToonParams = {Look.OutlineWidthScale, Look.RimScale, Look.SpecularScale, Look.ShadowScale};
    Out.ShadeColorFactor = {Look.ShadeColor.x, Look.ShadeColor.y, Look.ShadeColor.z, Out.ShadeColorFactor[3]};
    Out.OutlineColor = ToArray4(Look.OutlineColor);
    Out.SkinUnderFabric = ToArray4(Look.SkinUnderFabric);
    Out.Ior = Look.Ior;
    Out.SpecularFactor = Look.SpecularFactor;
    Out.SpecularColorFactor = {Look.SpecularColor.x, Look.SpecularColor.y, Look.SpecularColor.z};
    Out.ClearcoatFactor = Look.Clearcoat.x;
    Out.ClearcoatRoughnessFactor = Look.Clearcoat.y;
    Out.DetailUvScale = Look.DetailUvScale;
    Out.DetailNormalScale = Look.DetailNormalScale;
    Out.ReliefDepthM = Look.ReliefDepthM;
    Out.WindBend = Look.WindBend;
    Out.WindFlutterM = Look.WindFlutterM;
    Out.Translucency = Look.Translucency;
}

}  // namespace

const core::TypeDescriptor& MaterialLook::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MaterialLook>("A material's look in the cook.json / .material.json rule vocabulary")
            .Field("ShadingModel", &MaterialLook::ShadingModel)
            .Field("Role", &MaterialLook::Role)
            .Field("BaseColor", &MaterialLook::BaseColor)
            .LinearColor()
            .Describe("Base color rgb and alpha, multiplied with the albedo texture")
            .Field("EmissiveNits", &MaterialLook::EmissiveNits)
            .LinearColor()
            .Describe("Light the surface gives off, rgb in nits: a lit window ~ 100, a neon sign ~ 1000")
            .Field("Metallic", &MaterialLook::Metallic)
            .Range(0.0, 1.0)
            .Field("Roughness", &MaterialLook::Roughness)
            .Range(0.0, 1.0)
            .Field("NormalScale", &MaterialLook::NormalScale)
            .Field("OcclusionStrength", &MaterialLook::OcclusionStrength)
            .Range(0.0, 1.0)
            .Field("AlphaMode", &MaterialLook::AlphaMode)
            .Field("AlphaCutoff", &MaterialLook::AlphaCutoff)
            .Range(0.0, 1.0)
            .Field("DoubleSided", &MaterialLook::DoubleSided)
            .Field("Outline", &MaterialLook::Outline)
            .Describe("Toon: draws a line around this part")
            .Field("OutlineWidthScale", &MaterialLook::OutlineWidthScale)
            .Describe("Toon: how thick that line is, 1 as thick as the scene's Toon Shading sets it")
            .AtLeast(0.0)
            .SliderRange(0.0, 3.0)
            .Field("SeeThrough", &MaterialLook::SeeThrough)
            .Describe("Toon: an eye or brow that shows faintly through the hair in front of it")
            .Field("EyeParallax", &MaterialLook::EyeParallax)
            .Describe("Toon: the iris seems to lie inside the eye")
            .Field("FabricSheen", &MaterialLook::FabricSheen)
            .Describe("Toon: cloth with a soft glow on its edges")
            .Field("FaceFeatureMap", &MaterialLook::FaceFeatureMap)
            .Field("PaintedEyeHighlights", &MaterialLook::PaintedEyeHighlights)
            .Describe("Toon: this eye is painted with its highlights: they stay bright and the shader adds none")
            .Field("CustomParams", &MaterialLook::CustomParams)
            .Describe("What each value does is up to the custom shader")
            .Field("ShadingShift", &MaterialLook::ShadingShift)
            .Range(-1.0, 1.0)
            .Describe("Toon: higher is lit more")
            .Field("ShadeColor", &MaterialLook::ShadeColor)
            .LinearColor()
            .Field("OutlineColor", &MaterialLook::OutlineColor)
            .LinearColor()
            .Describe("Toon: color the line takes on, and how much of it (a) instead of the scene's")
            .Field("SkinUnderFabric", &MaterialLook::SkinUnderFabric)
            .LinearColor()
            .Describe("Toon: skin color that a stocking lets through, a = how much of it shows from straight ahead")
            .Field("RimScale", &MaterialLook::RimScale)
            .Describe("Toon: how bright the edge light is on this part, 1 as the scene sets it")
            .AtLeast(0.0)
            .SliderRange(0.0, 3.0)
            .Field("SpecularScale", &MaterialLook::SpecularScale)
            .Describe("Toon: how bright the shine is on this part, 1 as the scene sets it")
            .AtLeast(0.0)
            .SliderRange(0.0, 3.0)
            .Field("ShadowScale", &MaterialLook::ShadowScale)
            .Describe("Toon: how dark shadows cast on this part are, 0 for none")
            .Range(0.0, 1.0)
            .Field("Ior", &MaterialLook::Ior)
            .AtLeast(0.0)
            .Describe("0 (infinite) or at least 1")
            .Field("SpecularFactor", &MaterialLook::SpecularFactor)
            .Range(0.0, 1.0)
            .Field("SpecularColor", &MaterialLook::SpecularColor)
            .LinearColor()
            .Field("Clearcoat", &MaterialLook::Clearcoat)
            .Describe("Clearcoat factor, roughness")
            .Field("DetailUvScale", &MaterialLook::DetailUvScale)
            .Field("DetailNormalScale", &MaterialLook::DetailNormalScale)
            .Field("ReliefDepthM", &MaterialLook::ReliefDepthM)
            .AtLeast(0.0)
            .Describe(
                "How far the surface sinks where the albedo's alpha is 0; alpha 1 lies on the mesh. Brick ~ 0.01, 0 = "
                "flat"
            )
            .Field("WindBend", &MaterialLook::WindBend)
            .AtLeast(0.0)
            .Describe(
                "How many meters the top of a plant 1 m tall leans in a wind of 10 m/s; it grows with the square of "
                "the "
                "height. Grass ~ 1.5, a tree ~ 0.01, 0 = stiff"
            )
            .Field("WindFlutterM", &MaterialLook::WindFlutterM)
            .AtLeast(0.0)
            .Describe("How far leaves tremble in a wind of 10 m/s, in meters. Grass ~ 0.01")
            .Field("Translucency", &MaterialLook::Translucency)
            .Range(0.0, 1.0)
            .Describe("LitPbr: how much of the light on one side of a leaf shines out of the other. Leaves ~ 0.5")
            .Build();
    return Descriptor;
}

MaterialLook ReadMaterialLook(const MaterialBinaryDescription& Description) {
    const auto HasFlag = [&Description](u32 Flag) {
        return (Description.ToonFlags & Flag) != 0u;
    };
    const auto& Base = Description.BaseColorFactor;
    const auto& Emissive = Description.EmissiveNits;
    const auto& Shade = Description.ShadeColorFactor;
    const auto& Specular = Description.SpecularColorFactor;
    const auto ToVec4 = [](const std::array<f32, 4>& Values) {
        return core::Vec4{Values[0], Values[1], Values[2], Values[3]};
    };
    return MaterialLook{
        .ShadingModel = Description.ShadingModel,
        .Role = Description.PartRole,
        .BaseColor = ToVec4(Base),
        .EmissiveNits = {Emissive[0], Emissive[1], Emissive[2]},
        .Metallic = Description.MetallicFactor,
        .Roughness = Description.RoughnessFactor,
        .NormalScale = Description.NormalScale,
        .OcclusionStrength = Description.OcclusionStrength,
        .AlphaMode = Description.AlphaMode,
        .AlphaCutoff = Description.AlphaCutoff,
        .DoubleSided = Description.DoubleSided != 0u,
        .Outline = !HasFlag(MaterialToonFlags::DisableOutline),
        .OutlineWidthScale = Description.ToonParams[0],
        .SeeThrough = !HasFlag(MaterialToonFlags::DisableSeeThrough),
        .EyeParallax = HasFlag(MaterialToonFlags::EyeParallax),
        .FabricSheen = HasFlag(MaterialToonFlags::FabricSheen),
        .FaceFeatureMap = HasFlag(MaterialToonFlags::FaceFeatureMap),
        .PaintedEyeHighlights = HasFlag(MaterialToonFlags::PaintedEyeHighlights),
        .CustomParams = ToVec4(Description.CustomParams),
        .ShadingShift = Description.ShadingShift,
        .ShadeColor = {Shade[0], Shade[1], Shade[2]},
        .OutlineColor = ToVec4(Description.OutlineColor),
        .SkinUnderFabric = ToVec4(Description.SkinUnderFabric),
        .RimScale = Description.ToonParams[1],
        .SpecularScale = Description.ToonParams[2],
        .ShadowScale = Description.ToonParams[3],
        .Ior = Description.Ior,
        .SpecularFactor = Description.SpecularFactor,
        .SpecularColor = {Specular[0], Specular[1], Specular[2]},
        .Clearcoat = {Description.ClearcoatFactor, Description.ClearcoatRoughnessFactor},
        .DetailUvScale = Description.DetailUvScale,
        .DetailNormalScale = Description.DetailNormalScale,
        .ReliefDepthM = Description.ReliefDepthM,
        .WindBend = Description.WindBend,
        .WindFlutterM = Description.WindFlutterM,
        .Translucency = Description.Translucency,
    };
}

std::span<const std::string_view> MaterialRuleFieldKeys() {
    static const std::vector<std::string_view> Keys = CollectRuleFieldKeys();
    return Keys;
}

bool IsMaterialRuleField(std::string_view Key) {
    return std::ranges::contains(MaterialRuleFieldKeys(), Key);
}

core::Result<MaterialBinaryDescription> ApplyMaterialRuleFields(
    const core::Json& Rule,
    const MaterialBinaryDescription& Description,
    std::string_view ErrorPath
) {
    core::JsonObjectReader Reader(Rule, std::string(ErrorPath), core::JsonObjectReader::UnknownKeys::Allow);
    MaterialLook Look = ReadMaterialLook(Description);
    for (const core::FieldDescriptor& Field : MaterialLook::DescribeType().Fields) {
        ReadLookField(Reader, Field, Look);
    }
    CheckLook(Reader, Look);
    const bool SetsShadeColor = Reader.Has("ShadeColor");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    MaterialBinaryDescription Next = Description;
    WriteMaterialLook(Look, Next);
    if (SetsShadeColor) {
        Next.ToonFlags |= MaterialToonFlags::HasShadeColor;
    }
    return Next;
}

core::Json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description) {
    const MaterialLook Look = ReadMaterialLook(Description);
    core::Json Out = core::Json::MakeObject();
    for (const core::FieldDescriptor& Field : MaterialLook::DescribeType().Fields) {
        Out[Field.Name] = Field.ReadJson(&Look, core::FieldFilter::All);
    }
    if ((Description.ToonFlags & MaterialToonFlags::HasShadeColor) == 0u) {
        Out.Erase("ShadeColor");
    }
    return Out;
}

}  // namespace plana::asset
