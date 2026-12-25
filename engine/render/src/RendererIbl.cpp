#include "RendererState.h"
#include "plana/render/SkyAtmosphere.h"

namespace plana::render {

namespace {

// Matches the Mode of IblBake.slang.
enum class IblBakeMode : u32 {
    Sky,
    Irradiance,
    Prefilter,
    BrdfLut,
};

SkyCubeSizes GradientSkyCubes(u32 Resolution) {
    const u32 SkyDimension = std::clamp(Resolution, 64u, 1024u);
    return {
        .SkyDimension = SkyDimension,
        .SkyMips = LightSourceCubeMips(SkyDimension),
        .PrefilterDimension = SkyDimension / 2u
    };
}

SkyCubeSizes PanoramaSkyCubes(u32 Resolution) {
    const u32 SkyDimension = std::clamp(Resolution, 256u, 2048u);
    return {
        .SkyDimension = SkyDimension,
        .SkyMips = LightSourceCubeMips(SkyDimension),
        .PrefilterDimension = SkyDimension / 4u
    };
}

// The sky looks the same from places this close in height.
constexpr f32 SkyHeightToleranceKm = 0.02f;

bool GiveTheSameSky(const IblBakeInputs& A, const IblBakeInputs& B) {
    const auto Close = [](const core::Vec3& Left, const core::Vec3& Right) {
        return glm::length(Left - Right) <= 0.005f;
    };
    return Close(A.SunDirection, B.SunDirection) && A.SunLit == B.SunLit && Close(A.SkyZenithColor, B.SkyZenithColor) &&
        Close(A.SkyHorizonColor, B.SkyHorizonColor) && Close(A.GroundColor, B.GroundColor) &&
        A.SkyTextureBindless == B.SkyTextureBindless && A.SkyYawRadians == B.SkyYawRadians &&
        A.SkyAtmosphere == B.SkyAtmosphere && std::abs(A.CameraRadiusKm - B.CameraRadiusKm) <= SkyHeightToleranceKm &&
        A.SampleCount == B.SampleCount && A.CubeSizes == B.CubeSizes;
}

rhi::TextureDescription SkyTableDescription(u32 Width, u32 Height, const char* DebugName) {
    return rhi::TextureDescription{
        .Width = Width,
        .Height = Height,
        .PixelFormat = rhi::Format::RGBA16Float,
        .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
        .DebugName = DebugName,
    };
}

rhi::TextureDescription BakedCubeDescription(u32 Dimension, u32 MipLevels, const char* DebugName) {
    return rhi::TextureDescription{
        .Width = Dimension,
        .Height = Dimension,
        .MipLevels = MipLevels,
        .ArrayLayers = 6,
        .Dimension = rhi::TextureDimension::TextureCube,
        .PixelFormat = rhi::Format::RGBA16Float,
        .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
        .DebugName = DebugName,
    };
}

void DrawBake(
    rhi::CommandList& Command,
    rhi::GraphicsPipelineHandle Pipeline,
    const rhi::RenderAttachment& Target,
    u32 Dimension,
    const IblBakePushConstants& Push
) {
    rhi::RenderingInfo Info{};
    Info.RenderAreaWidth = Dimension;
    Info.RenderAreaHeight = Dimension;
    Info.ColorAttachments.push_back(Target);
    Command.BeginRendering(Info);
    DrawFullscreen(Command, Pipeline, Dimension, Dimension, Push);
    Command.EndRendering();
}

void DrawBakeOnCubeFaces(
    rhi::CommandList& Command,
    rhi::GraphicsPipelineHandle Pipeline,
    rhi::TextureHandle Cube,
    u32 Mip,
    u32 MipDimension,
    IblBakePushConstants Push
) {
    for (u32 Face = 0; Face < 6u; ++Face) {
        Push.FaceIndex = Face;
        const rhi::RenderAttachment Target{
            .Texture = Cube,
            .LoadClear = false,
            .UseSubresource = true,
            .MipLevel = Mip,
            .ArrayLayer = Face,
        };
        DrawBake(Command, Pipeline, Target, MipDimension, Push);
    }
}

}  // namespace

bool Renderer::ImplState::RecreateBakedTexture(SampledTexture& Texture, const rhi::TextureDescription& Description) {
    DestroySampledTexture(RhiDevice, Texture);
    const core::Result<SampledTexture> Created = CreateSampledTexture(RhiDevice, LinearClampSampler, Description, {});
    if (!Created) {
        PLANA_LOG_ERROR("{}: {}", Description.DebugName, Created.error().Message);
        return false;
    }
    Texture = *Created;
    return true;
}

bool Renderer::ImplState::CreateIblTextures() {
    return RecreateBakedTexture(
               Ibl.IrradianceCube,
               BakedCubeDescription(IrradianceCubeDimension, 1, "IblIrradianceCubemap")
           ) &&
        RecreateBakedTexture(
               Ibl.BrdfLut,
               rhi::TextureDescription{
                   .Width = BrdfLutDimension,
                   .Height = BrdfLutDimension,
                   .PixelFormat = rhi::Format::RG16Float,
                   .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                   .DebugName = "IblBrdfLut",
               }
        ) &&
        RecreateBakedTexture(Ibl.SkyTransmittance, SkyTableDescription(256, 64, "SkyTransmittance")) &&
        RecreateBakedTexture(Ibl.SkyMultiScattering, SkyTableDescription(32, 32, "SkyMultiScattering")) &&
        RecreateBakedTexture(Ibl.SkyTable, SkyTableDescription(SkyTableWidth, SkyTableHeight, "SkyTable"));
}

IblBakeInputs Renderer::ImplState::GatherIblBakeInputs(const core::Vec3& SafeSunDirection) {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    IblBakeInputs Inputs{
        .SunDirection = SafeSunDirection,
        .SunLit = Environment.SunIntensity > 0.0f,
        .SkyZenithColor = Environment.SkyZenithColor,
        .SkyHorizonColor = Environment.SkyHorizonColor,
        .GroundColor = Environment.GroundColor,
        .SkyYawRadians = Environment.SkyYawRadians,
        .SampleCount = Advanced.SkyLightSampleCount,
    };
    if (Environment.SkyAtmosphere) {
        Inputs.SkyAtmosphere = Environment.SkyAtmosphere;
        Inputs.CameraRadiusKm = RadiusKmAt(*Environment.SkyAtmosphere, ActiveScene.Camera.WorldOrigin.Y);
    } else if (!Environment.SkyTexturePath.empty() && Assets != nullptr) {
        Inputs.SkyTextureBindless = AssetCache.ResolveTexture(*Assets, Environment.SkyTexturePath, true);
    }
    Inputs.CubeSizes = Inputs.HasSkyTexture() ? PanoramaSkyCubes(Advanced.SkyPanoramaCubeResolution)
                                              : GradientSkyCubes(Advanced.SkyGradientCubeResolution);
    return Inputs;
}

void Renderer::ImplState::BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection) {
    const IblBakeInputs Inputs = GatherIblBakeInputs(SafeSunDirection);
    if (Ibl.BakedFrom.has_value() && GiveTheSameSky(*Ibl.BakedFrom, Inputs)) {
        return;
    }
    PLANA_PROFILE_SCOPE("Renderer::BakeIblEnvironment");
    const SkyCubeSizes& Sizes = Inputs.CubeSizes;
    if (Ibl.CubeSizes != Sizes) {
        Ibl.BakedFrom.reset();
        Ibl.CubeSizes = SkyCubeSizes{};
        if (!RecreateBakedTexture(
                Ibl.SkyCube,
                BakedCubeDescription(Sizes.SkyDimension, Sizes.SkyMips, "IblSkyCubemap")
            ) ||
            !RecreateBakedTexture(
                Ibl.PrefilteredCube,
                BakedCubeDescription(Sizes.PrefilterDimension, PrefilterCubeMips, "IblPrefilteredCubemap")
            )) {
            return;
        }
        Ibl.CubeSizes = Sizes;
    }
    const bool Baked = RhiDevice.RecordBeforeFrame([&](rhi::CommandList& Command) {
        if (Inputs.SkyAtmosphere) {
            BakeSkyTables(Command, Inputs);
        }
        BakeSkyCube(Command, Inputs);
        BakeSkyLighting(Command, Inputs);
        if (!Ibl.BrdfLutBaked) {
            BakeBrdfLut(Command);
        }
    });
    if (Baked) {
        Ibl.BrdfLutBaked = true;
        Ibl.BakedFrom = Inputs;
    }
}

void Renderer::ImplState::BakeSkyTables(rhi::CommandList& Command, const IblBakeInputs& Inputs) {
    const SkyAtmospherePushConstants Push{
        .LightDirection = core::Vec4{Inputs.SunDirection, 0.0f},
        .GroundColor = core::Vec4{Inputs.GroundColor, 1.0f},
        .HazeScale = Inputs.SkyAtmosphere->HazeScale,
        .CameraRadiusKm = Inputs.CameraRadiusKm,
        .TransmittanceBindless = Ibl.SkyTransmittance.BindlessIndex,
        .MultiScatteringBindless = Ibl.SkyMultiScattering.BindlessIndex,
    };
    const auto Draw = [&](const SampledTexture& Table, rhi::GraphicsPipelineHandle Pipeline, u32 Width, u32 Height) {
        Command.TextureTransition(Table.Texture, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
        rhi::RenderingInfo Info{};
        Info.RenderAreaWidth = Width;
        Info.RenderAreaHeight = Height;
        Info.ColorAttachments.push_back(rhi::RenderAttachment{.Texture = Table.Texture, .LoadClear = false});
        Command.BeginRendering(Info);
        DrawFullscreen(Command, Pipeline, Width, Height, Push);
        Command.EndRendering();
        Command.TextureTransition(Table.Texture, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
    };
    // Each table reads the ones before it.
    Draw(Ibl.SkyTransmittance, Pipelines.SkyTransmittancePipeline, 256, 64);
    Draw(Ibl.SkyMultiScattering, Pipelines.SkyMultiScatteringPipeline, 32, 32);
    Draw(Ibl.SkyTable, Pipelines.SkyTablePipeline, SkyTableWidth, SkyTableHeight);
}

void Renderer::ImplState::BakeSkyCube(rhi::CommandList& Command, const IblBakeInputs& Inputs) {
    IblBakePushConstants Push{};
    Push.Mode = static_cast<u32>(IblBakeMode::Sky);
    Push.SunDirectionAndRoughness = core::Vec4{Inputs.SunDirection, 0.0f};
    Push.SunLit = Inputs.SunLit ? 1u : 0u;
    Push.ZenithColor = core::Vec4{Inputs.SkyZenithColor, 1.0f};
    Push.HorizonColor = core::Vec4{Inputs.SkyHorizonColor, 1.0f};
    Push.GroundColor = core::Vec4{Inputs.GroundColor, 1.0f};
    Push.SourceCubeBindless = Ibl.SkyCube.BindlessIndex;
    Push.SampleCount = 1;
    Push.SkyTextureBindless = Inputs.SkyTextureBindless;
    Push.SkyYawRadians = Inputs.SkyYawRadians;
    if (Inputs.SkyAtmosphere) {
        Push.SkyTableBindless = Ibl.SkyTable.BindlessIndex;
        Push.CameraRadiusKm = Inputs.CameraRadiusKm;
    }

    const rhi::TextureHandle Cube = Ibl.SkyCube.Texture;
    Command.TextureTransition(Cube, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    for (u32 Mip = 0; Mip < Inputs.CubeSizes.SkyMips; ++Mip) {
        const u32 MipDimension = std::max(1u, Inputs.CubeSizes.SkyDimension >> Mip);
        Push.PanoramaCubeDimension = MipDimension;
        DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Cube, Mip, MipDimension, Push);
    }
    Command.TextureTransition(Cube, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

void Renderer::ImplState::BakeSkyLighting(rhi::CommandList& Command, const IblBakeInputs& Inputs) {
    IblBakePushConstants Push{};
    Push.SourceCubeBindless = Ibl.SkyCube.BindlessIndex;
    Push.SampleCount = Inputs.SampleCount;
    Push.PanoramaCubeDimension = Inputs.HasSkyTexture() ? Inputs.CubeSizes.SkyDimension : 0u;

    Push.Mode = static_cast<u32>(IblBakeMode::Irradiance);
    const rhi::TextureHandle Irradiance = Ibl.IrradianceCube.Texture;
    Command.TextureTransition(Irradiance, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Irradiance, 0, IrradianceCubeDimension, Push);
    Command.TextureTransition(Irradiance, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);

    Push.Mode = static_cast<u32>(IblBakeMode::Prefilter);
    const rhi::TextureHandle Prefiltered = Ibl.PrefilteredCube.Texture;
    Command.TextureTransition(Prefiltered, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
        const u32 MipDimension = std::max(1u, Inputs.CubeSizes.PrefilterDimension >> Mip);
        const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
        Push.SunDirectionAndRoughness = core::Vec4{Inputs.SunDirection, Roughness};
        DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Prefiltered, Mip, MipDimension, Push);
    }
    Command.TextureTransition(Prefiltered, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

void Renderer::ImplState::BakeBrdfLut(rhi::CommandList& Command) {
    IblBakePushConstants Push{};
    Push.Mode = static_cast<u32>(IblBakeMode::BrdfLut);
    Push.SampleCount = 128;
    const rhi::TextureHandle Lut = Ibl.BrdfLut.Texture;
    Command.TextureTransition(Lut, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    const rhi::RenderAttachment Target{.Texture = Lut, .LoadClear = false};
    DrawBake(Command, Pipelines.IblBrdfLutPipeline, Target, BrdfLutDimension, Push);
    Command.TextureTransition(Lut, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

}  // namespace plana::render
