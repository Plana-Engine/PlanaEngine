#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// Private renderer header: the C++ mirrors of the Slang GPU structs (tests add engine/render/src to the include path).
#include "RendererGpuTypes.h"
#include "TestConsoleSilence.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/rhi/ShaderCompiler.h"

// The renderer uploads GpuSceneGlobals / GpuInstanceData / GpuMaterialData / GpuLocalLight / GpuLocalShadow /
// GpuReflectionProbe / GpuOcclusionCullParams as raw C++ bytes, and the shaders read them through the Slang structs in
// PbrCommon.slang. The C++ static_asserts only pin total sizes, so two fields swapped or retyped at the same size would
// render wrong without any error. This test compiles a probe shader that reads each struct from a StructuredBuffer,
// takes Slang's own byte layout from reflection, and requires every field to match its C++ twin by name, offset and
// size.

namespace {

struct CppField {
    std::string Name;
    plana::u32 OffsetBytes = 0;
    plana::u32 SizeBytes = 0;
};

#define PLANA_CPP_FIELD(Type, Member) \
    CppField { \
        .Name = #Member, .OffsetBytes = static_cast<plana::u32>(offsetof(Type, Member)), \
        .SizeBytes = static_cast<plana::u32>(sizeof(Type::Member)) \
    }

std::filesystem::path GetShaderSourceDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return std::filesystem::path{PLANA_TEST_CONTENT_DIR}.parent_path() / "engine" / "render" / "shaders";
#else
    return std::filesystem::current_path() / "engine" / "render" / "shaders";
#endif
}

const plana::rhi::ReflectedBinding* FindBinding(const plana::rhi::ShaderReflection& Reflection, const char* Name) {
    for (const plana::rhi::ReflectedBinding& Binding : Reflection.Bindings) {
        if (Binding.Name == Name) {
            return &Binding;
        }
    }
    return nullptr;
}

void RequireSameLayout(
    const plana::rhi::ShaderReflection& Reflection,
    const char* BindingName,
    plana::u32 CppSizeBytes,
    const std::vector<CppField>& CppFields
) {
    INFO("struct read through " << BindingName);
    const plana::rhi::ReflectedBinding* Binding = FindBinding(Reflection, BindingName);
    REQUIRE(Binding != nullptr);
    CHECK(Binding->ElementStrideBytes == CppSizeBytes);
    REQUIRE(Binding->ElementFields.size() == CppFields.size());
    for (std::size_t Index = 0; Index < CppFields.size(); ++Index) {
        const plana::rhi::ReflectedStructField& Slang = Binding->ElementFields[Index];
        const CppField& Cpp = CppFields[Index];
        INFO(
            "field #" << Index << ": Slang " << Slang.Name << " @" << Slang.OffsetBytes << " (" << Slang.SizeBytes
                      << " B), C++ " << Cpp.Name << " @" << Cpp.OffsetBytes << " (" << Cpp.SizeBytes << " B)"
        );
        CHECK(Slang.Name == Cpp.Name);
        CHECK(Slang.OffsetBytes == Cpp.OffsetBytes);
        CHECK(Slang.SizeBytes == Cpp.SizeBytes);
    }
}

}  // namespace

TEST_CASE("Slang GPU struct layouts match their C++ mirrors field by field", "[render][guardrails]") {
    using plana::render::GpuDecal;
    using plana::render::GpuGiVolume;
    using plana::render::GpuInstanceData;
    using plana::render::GpuLocalLight;
    using plana::render::GpuLocalShadow;
    using plana::render::GpuMaterialData;
    using plana::render::GpuOcclusionCullParams;
    using plana::render::GpuParticleEmitter;
    using plana::render::GpuReflectionProbe;
    using plana::render::GpuSceneGlobals;

    const std::filesystem::path ShaderDirectory = GetShaderSourceDirectory();
    if (!std::filesystem::exists(ShaderDirectory / "PbrCommon.slang")) {
        SKIP("Slang shader sources are not available next to the test content directory");
    }

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(plana::rhi::ShaderCompilerConfig{}));

    const char* ProbeSource = R"(
        import PbrCommon;

        [[vk::binding(1, 0)]] StructuredBuffer<GpuParticleEmitter> ParticleEmitterBuffers[];

        [[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuDecal> DecalBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuReflectionProbe> ReflectionProbeBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuOcclusionCullParams> OcclusionCullParamsBuffers[];
        [[vk::binding(1, 0)]] StructuredBuffer<GpuGiVolume> GiVolumeLayoutBuffers[];
        [[vk::binding(1, 0)]] RWStructuredBuffer<float4> ProbeOutBuffers[];

        [shader("compute")]
        [numthreads(1, 1, 1)]
        void LayoutProbeMain(uint3 Tid : SV_DispatchThreadID) {
            ProbeOutBuffers[0][Tid.x] = float4(
                SceneGlobalsBuffers[0][0].CameraParams.x,
                InstanceBuffers[0][Tid.x].TintColor.x,
                MaterialBuffers[0][Tid.x].PbrFactors.x,
                LocalLightBuffers[0][Tid.x].SpotParams.x + LocalShadowBuffers[0][Tid.x].AtlasRect.x +
                    DecalBuffers[0][Tid.x].Params.x +
                    ReflectionProbeBuffers[0][Tid.x].CenterAndBlendDistance.x +
                    OcclusionCullParamsBuffers[0][Tid.x].DepthSize.x +
                    GiVolumeLayoutBuffers[0][Tid.x].Origin.x + ParticleEmitterBuffers[0][Tid.x].AccelerationAndTurbulence.x
            );
        }
    )";

    const plana::rhi::CompiledShaderBlob Compiled = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "GpuStructLayoutProbe",
            .SourceCode = ProbeSource,
            .EntryPoint = "LayoutProbeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
            .SearchPaths = {ShaderDirectory.string()},
        }
    );
    INFO("Slang diagnostics: " << Compiled.Diagnostics);
    REQUIRE(Compiled.Success);
    const plana::rhi::ShaderReflection& Reflection = Compiled.Reflection;

    RequireSameLayout(
        Reflection,
        "SceneGlobalsBuffers",
        sizeof(GpuSceneGlobals),
        {
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraRelativeViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, UnjitteredViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, PreviousUnjitteredViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, InverseViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, CascadeViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, CascadeEndDistances),
            PLANA_CPP_FIELD(GpuSceneGlobals, SunDirectionAndIntensity),
            PLANA_CPP_FIELD(GpuSceneGlobals, SunColorAndIblIntensity),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyHorizonColor),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyZenithColor),
            PLANA_CPP_FIELD(GpuSceneGlobals, GroundAlbedoColor),
            PLANA_CPP_FIELD(GpuSceneGlobals, IrradianceCubeBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, PrefilteredCubeBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyCubeBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, BrdfLutBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ShadowArrayBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, CascadeCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, ExtraVertexBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, MaterialBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ShadowNormalBias),
            PLANA_CPP_FIELD(GpuSceneGlobals, SunShadowTexel),
            PLANA_CPP_FIELD(GpuSceneGlobals, VisualizationMode),
            PLANA_CPP_FIELD(GpuSceneGlobals, ScreenOcclusionBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraRelativeView),
            PLANA_CPP_FIELD(GpuSceneGlobals, ViewportSizeAndInverse),
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonLightParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonSssTintAndStrength),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonRimColorAndStrength),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonRimParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonFaceParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonHairShadowParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonHairSpecularParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonHairSpecularParams2),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonEyeParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonSpecularParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonOutlineParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonOutlineColorAndBias),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonRampAtlasBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonMatCapBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, PrepassDepthBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonScreenAoStrength),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalLightBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterGridBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterLightIndexBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalLightCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterTilesX),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterTilesY),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterSlices),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonKeyLightIndex),
            PLANA_CPP_FIELD(GpuSceneGlobals, ClusterZParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalShadowBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalShadowAtlasBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalShadowCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalShadowAtlasTexel),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonIndirectParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonIndirectRangeAndOutline),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonLightLimitParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonSeeThroughParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonFabricParams),
            PLANA_CPP_FIELD(GpuSceneGlobals, ReflectionProbeBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ReflectionProbeCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, ScreenReflectionBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonHairDepthBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ToonFaceDepthBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ShadingEyePosition),
            PLANA_CPP_FIELD(GpuSceneGlobals, FogParamsBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, FogIntegratedBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraOrthographic),
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraOrthographicHalfHeight),
            PLANA_CPP_FIELD(GpuSceneGlobals, DecalBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, DecalClusterGridBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, DecalClusterIndexBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, DecalCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiVolumeBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiVolumeCount),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiIrradianceBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiDistanceBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiProbeStateBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiSurfaceBias),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalShadowFilterScale),
            PLANA_CPP_FIELD(GpuSceneGlobals, ExposureBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, CascadeCasterMapBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, LocalCasterMapBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiIrradianceAtlasBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiDistanceAtlasBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, DeformedVertexBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, VertexBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, IndexBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, InstanceBufferBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, WaterRippleBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, WaterRippleCorner),
            PLANA_CPP_FIELD(GpuSceneGlobals, SunVisibilityBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, CameraExposure),
            PLANA_CPP_FIELD(GpuSceneGlobals, AreaLightTableBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, FirstLightWithSource),
            PLANA_CPP_FIELD(GpuSceneGlobals, FirstRectLight),
            PLANA_CPP_FIELD(GpuSceneGlobals, LightSourceShare),
            PLANA_CPP_FIELD(GpuSceneGlobals, GiLookupBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, PanelDiffuseBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, PanelSpecularBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, ReflectionDepthBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, MaterialMipBias),
            PLANA_CPP_FIELD(GpuSceneGlobals, SunShadowFilterScale),
            PLANA_CPP_FIELD(GpuSceneGlobals, SceneBehindColorBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, PatternOriginAndTime),
            PLANA_CPP_FIELD(GpuSceneGlobals, CloudSunlightAndCover),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyCoverViewProj),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyCoverBindless),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyCoverWidthM),
            PLANA_CPP_FIELD(GpuSceneGlobals, SkyCoverDepthM),
            PLANA_CPP_FIELD(GpuSceneGlobals, CloudTransmittance),
            PLANA_CPP_FIELD(GpuSceneGlobals, LightningDirectionAndLight),
            PLANA_CPP_FIELD(GpuSceneGlobals, WeatherWindMps),
            PLANA_CPP_FIELD(GpuSceneGlobals, CloudColor),
            PLANA_CPP_FIELD(GpuSceneGlobals, GroundWetness),
            PLANA_CPP_FIELD(GpuSceneGlobals, PuddleFill),
            PLANA_CPP_FIELD(GpuSceneGlobals, SnowCover),
            PLANA_CPP_FIELD(GpuSceneGlobals, RainMmPerHour),
        }
    );

    RequireSameLayout(
        Reflection,
        "InstanceBuffers",
        sizeof(GpuInstanceData),
        {
            PLANA_CPP_FIELD(GpuInstanceData, CameraRelativeModel),
            PLANA_CPP_FIELD(GpuInstanceData, PreviousCameraRelativeModel),
            PLANA_CPP_FIELD(GpuInstanceData, BoundingSphere),
            PLANA_CPP_FIELD(GpuInstanceData, TintColor),
            PLANA_CPP_FIELD(GpuInstanceData, FirstIndex),
            PLANA_CPP_FIELD(GpuInstanceData, IndexCount),
            PLANA_CPP_FIELD(GpuInstanceData, BaseVertex),
            PLANA_CPP_FIELD(GpuInstanceData, MaterialIndex),
            PLANA_CPP_FIELD(GpuInstanceData, UvScale),
            PLANA_CPP_FIELD(GpuInstanceData, Flags),
            PLANA_CPP_FIELD(GpuInstanceData, ExtraVertexBase),
            PLANA_CPP_FIELD(GpuInstanceData, DeformedVertexBase),
            PLANA_CPP_FIELD(GpuInstanceData, EmissionScale),
            PLANA_CPP_FIELD(GpuInstanceData, SourceOfLight),
            PLANA_CPP_FIELD(GpuInstanceData, FaceCenterAndRadius),
            PLANA_CPP_FIELD(GpuInstanceData, FaceForward),
            PLANA_CPP_FIELD(GpuInstanceData, FaceRight),
            PLANA_CPP_FIELD(GpuInstanceData, ShaderParams),
        }
    );

    RequireSameLayout(
        Reflection,
        "MaterialBuffers",
        sizeof(GpuMaterialData),
        {
            PLANA_CPP_FIELD(GpuMaterialData, BaseColorFactor),
            PLANA_CPP_FIELD(GpuMaterialData, EmissiveNitsAndNormalScale),
            PLANA_CPP_FIELD(GpuMaterialData, PbrFactors),
            PLANA_CPP_FIELD(GpuMaterialData, AlbedoBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, NormalBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, OrmBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, EmissiveBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, CustomBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, ShadingModel),
            PLANA_CPP_FIELD(GpuMaterialData, MaterialFlags),
            PLANA_CPP_FIELD(GpuMaterialData, PartRole),
            PLANA_CPP_FIELD(GpuMaterialData, CustomParams),
            PLANA_CPP_FIELD(GpuMaterialData, ToonParams),
            PLANA_CPP_FIELD(GpuMaterialData, ShadeColorFactor),
            PLANA_CPP_FIELD(GpuMaterialData, OutlineColor),
            PLANA_CPP_FIELD(GpuMaterialData, RampBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, FaceSdfBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, MatCapBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, ToonFlags),
            PLANA_CPP_FIELD(GpuMaterialData, DielectricSpecular),
            PLANA_CPP_FIELD(GpuMaterialData, ClearcoatAndRelief),
            PLANA_CPP_FIELD(GpuMaterialData, DetailNormalBindlessIndex),
            PLANA_CPP_FIELD(GpuMaterialData, DetailUvScale),
            PLANA_CPP_FIELD(GpuMaterialData, DetailNormalScale),
            PLANA_CPP_FIELD(GpuMaterialData, ToonControlBindlessIndex),
        }
    );

    RequireSameLayout(
        Reflection,
        "LocalLightBuffers",
        sizeof(GpuLocalLight),
        {
            PLANA_CPP_FIELD(GpuLocalLight, PositionAndRange),
            PLANA_CPP_FIELD(GpuLocalLight, RadianceAndType),
            PLANA_CPP_FIELD(GpuLocalLight, DirectionAndCosOuter),
            PLANA_CPP_FIELD(GpuLocalLight, SpotParams),
            PLANA_CPP_FIELD(GpuLocalLight, CookieRightAndTexture),
            PLANA_CPP_FIELD(GpuLocalLight, IesProfile),
            PLANA_CPP_FIELD(GpuLocalLight, RectSizeAndSource),
        }
    );

    RequireSameLayout(
        Reflection,
        "DecalBuffers",
        sizeof(GpuDecal),
        {
            PLANA_CPP_FIELD(GpuDecal, RightAndTexture),
            PLANA_CPP_FIELD(GpuDecal, Up),
            PLANA_CPP_FIELD(GpuDecal, Forward),
            PLANA_CPP_FIELD(GpuDecal, CenterAndWetness),
            PLANA_CPP_FIELD(GpuDecal, ColorAndOpacity),
            PLANA_CPP_FIELD(GpuDecal, Params),
        }
    );

    RequireSameLayout(
        Reflection,
        "LocalShadowBuffers",
        sizeof(GpuLocalShadow),
        {
            PLANA_CPP_FIELD(GpuLocalShadow, CameraRelativeViewProj),
            PLANA_CPP_FIELD(GpuLocalShadow, AtlasRect),
        }
    );

    RequireSameLayout(
        Reflection,
        "ReflectionProbeBuffers",
        sizeof(GpuReflectionProbe),
        {
            PLANA_CPP_FIELD(GpuReflectionProbe, CenterAndBlendDistance),
            PLANA_CPP_FIELD(GpuReflectionProbe, HalfExtents),
            PLANA_CPP_FIELD(GpuReflectionProbe, PrefilteredCubeBindless),
            PLANA_CPP_FIELD(GpuReflectionProbe, IrradianceCubeBindless),
            PLANA_CPP_FIELD(GpuReflectionProbe, Reserved0),
            PLANA_CPP_FIELD(GpuReflectionProbe, Reserved1),
        }
    );

    RequireSameLayout(
        Reflection,
        "GiVolumeLayoutBuffers",
        sizeof(GpuGiVolume),
        {
            PLANA_CPP_FIELD(GpuGiVolume, Origin),
            PLANA_CPP_FIELD(GpuGiVolume, Spacing),
            PLANA_CPP_FIELD(GpuGiVolume, CountsAndFirst),
        }
    );

    RequireSameLayout(
        Reflection,
        "OcclusionCullParamsBuffers",
        sizeof(GpuOcclusionCullParams),
        {
            PLANA_CPP_FIELD(GpuOcclusionCullParams, FrustumPlanes),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, ViewProj),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, InstanceCount),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, IndirectSliceCapacity),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, DepthPyramidLevelCount),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, Reserved0),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, DepthSize),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, DepthPyramidBaseSize),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, FirstEarlyView),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, FirstLateView),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, Reserved1),
            PLANA_CPP_FIELD(GpuOcclusionCullParams, DepthPyramidLevelOffsets),
        }
    );

    RequireSameLayout(
        Reflection,
        "ParticleEmitterBuffers",
        sizeof(GpuParticleEmitter),
        {
            PLANA_CPP_FIELD(GpuParticleEmitter, AnchorAndDrag),
            PLANA_CPP_FIELD(GpuParticleEmitter, SpeedAndLifetime),
            PLANA_CPP_FIELD(GpuParticleEmitter, SizeAndEmissive),
            PLANA_CPP_FIELD(GpuParticleEmitter, ColorMin),
            PLANA_CPP_FIELD(GpuParticleEmitter, ColorMax),
            PLANA_CPP_FIELD(GpuParticleEmitter, AccelerationAndTurbulence),
            PLANA_CPP_FIELD(GpuParticleEmitter, SlotOffset),
            PLANA_CPP_FIELD(GpuParticleEmitter, Capacity),
            PLANA_CPP_FIELD(GpuParticleEmitter, NextParticle),
            PLANA_CPP_FIELD(GpuParticleEmitter, SpawnRadiusM),
            PLANA_CPP_FIELD(GpuParticleEmitter, ConeHalfAngleRadians),
            PLANA_CPP_FIELD(GpuParticleEmitter, SizeKeyCount),
            PLANA_CPP_FIELD(GpuParticleEmitter, ColorKeyCount),
            PLANA_CPP_FIELD(GpuParticleEmitter, Flags),
            PLANA_CPP_FIELD(GpuParticleEmitter, SizeKeys),
            PLANA_CPP_FIELD(GpuParticleEmitter, ColorKeyLifeFractions),
            PLANA_CPP_FIELD(GpuParticleEmitter, ColorKeys),
            PLANA_CPP_FIELD(GpuParticleEmitter, Rotation),
            PLANA_CPP_FIELD(GpuParticleEmitter, Flipbook),
            PLANA_CPP_FIELD(GpuParticleEmitter, TextureBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, FlipbookColumns),
            PLANA_CPP_FIELD(GpuParticleEmitter, FlipbookRows),
            PLANA_CPP_FIELD(GpuParticleEmitter, DrawRun),
            PLANA_CPP_FIELD(GpuParticleEmitter, DepthCollision),
            PLANA_CPP_FIELD(GpuParticleEmitter, FirstMeshInstance),
            PLANA_CPP_FIELD(GpuParticleEmitter, InstancesPerParticle),
            PLANA_CPP_FIELD(GpuParticleEmitter, TurbulenceScaleM),
            PLANA_CPP_FIELD(GpuParticleEmitter, StandingHeightRatio),
            PLANA_CPP_FIELD(GpuParticleEmitter, FirstRayInstance),
            PLANA_CPP_FIELD(GpuParticleEmitter, SixWayNegativeBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, FlipbookMotionBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, SelfShadow),
            PLANA_CPP_FIELD(GpuParticleEmitter, DissolveMaskBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, DistortionMaskBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, DissolveKeyCount),
            PLANA_CPP_FIELD(GpuParticleEmitter, AlphaMaskBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, DissolveKeys),
            PLANA_CPP_FIELD(GpuParticleEmitter, DissolveEdge),
            PLANA_CPP_FIELD(GpuParticleEmitter, UvMotion),
            PLANA_CPP_FIELD(GpuParticleEmitter, Distortion),
            PLANA_CPP_FIELD(GpuParticleEmitter, EmissionBindless),
            PLANA_CPP_FIELD(GpuParticleEmitter, ConeInnerHalfAngleRadians),
            PLANA_CPP_FIELD(GpuParticleEmitter, FirstEffectEmitter),
            PLANA_CPP_FIELD(GpuParticleEmitter, EffectEmitterCount),
            PLANA_CPP_FIELD(GpuParticleEmitter, SourceAndPull),
            PLANA_CPP_FIELD(GpuParticleEmitter, SourceAxisAndSwirl),
            PLANA_CPP_FIELD(GpuParticleEmitter, SpawnRingAndEndRadius),
        }
    );

    Compiler.Shutdown();
}
