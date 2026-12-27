#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <string_view>

#include "RendererGpuTypes.h"
#include "TestConsoleSilence.h"
#include "TestValueOf.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/rhi/ShaderCompiler.h"

// C++ and the shaders read the same structs from GpuTypes.slang. This test compiles a probe shader that reads each one
// from a StructuredBuffer and checks that Slang lays it out without the padding a C++ compiler may add.

namespace {

struct BufferStruct {
    const char* BindingName;
    plana::u32 SizeBytes;
    std::string_view LastField;
    plana::u32 LastFieldOffsetBytes;
};

#define PLANA_BUFFER_STRUCT(BindingName, Type, LastField) \
    BufferStruct { \
        BindingName, static_cast<plana::u32>(sizeof(Type)), #LastField, \
            static_cast<plana::u32>(offsetof(Type, LastField)) \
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

}  // namespace

TEST_CASE("Slang and C++ lay out the shared GPU structs alike", "[render][guardrails]") {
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

    const plana::core::Result<plana::rhi::CompiledShaderBlob> Compiled = Compiler.Compile(
        plana::rhi::ShaderCompileOptions{
            .ModuleName = "GpuStructLayoutProbe",
            .SourceCode = ProbeSource,
            .EntryPoint = "LayoutProbeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
            .SearchPaths = {ShaderDirectory.string()},
        }
    );
    INFO("Slang diagnostics: " << plana::test::WhyFailed(Compiled));
    REQUIRE(Compiled);
    const plana::rhi::ShaderReflection& Reflection = Compiled->Reflection;

    for (const BufferStruct& Cpp : {
             PLANA_BUFFER_STRUCT("SceneGlobalsBuffers", GpuSceneGlobals, CloudTravelKm),
             PLANA_BUFFER_STRUCT("InstanceBuffers", GpuInstanceData, CopyLocalModel),
             PLANA_BUFFER_STRUCT("MaterialBuffers", GpuMaterialData, SkinUnderFabric),
             PLANA_BUFFER_STRUCT("LocalLightBuffers", GpuLocalLight, RectSizeAndSource),
             PLANA_BUFFER_STRUCT("DecalBuffers", GpuDecal, Params),
             PLANA_BUFFER_STRUCT("LocalShadowBuffers", GpuLocalShadow, AtlasRect),
             PLANA_BUFFER_STRUCT("ReflectionProbeBuffers", GpuReflectionProbe, Reserved1),
             PLANA_BUFFER_STRUCT("GiVolumeLayoutBuffers", GpuGiVolume, CountsAndFirst),
             PLANA_BUFFER_STRUCT("OcclusionCullParamsBuffers", GpuOcclusionCullParams, DepthPyramidLevelOffsets),
             PLANA_BUFFER_STRUCT("ParticleEmitterBuffers", GpuParticleEmitter, SpawnRingAndEndRadius),
         }) {
        INFO("struct read through " << Cpp.BindingName);
        const plana::rhi::ReflectedBinding* Binding = FindBinding(Reflection, Cpp.BindingName);
        REQUIRE(Binding != nullptr);
        CHECK(Binding->ElementStrideBytes == Cpp.SizeBytes);
        REQUIRE_FALSE(Binding->ElementFields.empty());
        CHECK(Binding->ElementFields.back().Name == Cpp.LastField);
        CHECK(Binding->ElementFields.back().OffsetBytes == Cpp.LastFieldOffsetBytes);
    }

    Compiler.Shutdown();
}
