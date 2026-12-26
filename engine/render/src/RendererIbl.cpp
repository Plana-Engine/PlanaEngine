#include "RendererState.h"
#include "plana/core/EngineAssets.h"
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

// 0.03 degrees of the sun: near the horizon the light of the sky changes by about 1 % over that.
constexpr f32 SkyChangeTolerance = 0.0005f;

// The tables with the sky cube, the irradiance, then the mips of the prefiltered cube.
constexpr u32 SkyRefreshSteps = 2u + PrefilterCubeMips;

// The light of the sky follows the clouds in steps of half a kilometer and of half a percent of cover.
bool AreCloudsClose(const GpuClouds& A, const GpuClouds& B) {
    constexpr f32 StepKm = 0.5f;
    constexpr f32 CoverStep = 0.005f;
    const core::Vec2 Apart = A.PatternOffset - B.PatternOffset;
    const core::Vec2 Shortest = Apart - glm::round(Apart);
    if (A.Cover <= 0.0f && B.Cover <= 0.0f) {
        return true;
    }
    return std::abs(A.Cover - B.Cover) <= CoverStep &&
        glm::length(Shortest) * static_cast<f32>(CloudTileKm) <= StepKm && A.TowersBindless == B.TowersBindless;
}

bool GiveTheSameSky(const IblBakeInputs& A, const IblBakeInputs& B) {
    const auto Close = [](const core::Vec3& Left, const core::Vec3& Right) {
        return glm::length(Left - Right) <= SkyChangeTolerance;
    };
    return Close(A.DirectionToSun, B.DirectionToSun) && A.SunLit == B.SunLit &&
        Close(A.SkyZenithColor, B.SkyZenithColor) && Close(A.SkyHorizonColor, B.SkyHorizonColor) &&
        Close(A.GroundColor, B.GroundColor) && A.SkyTextureBindless == B.SkyTextureBindless &&
        A.SkyYawRadians == B.SkyYawRadians && A.SkyAtmosphere == B.SkyAtmosphere &&
        AreCloudsClose(A.Clouds, B.Clouds) && std::abs(A.CameraRadiusKm - B.CameraRadiusKm) <= SkyHeightToleranceKm &&
        A.SampleCount == B.SampleCount && A.CubeSizes == B.CubeSizes;
}

// Cosine of 10 degrees. A sun that travels a day in minutes stays below it during a refresh, a cut to another time of
// day does not.
constexpr f32 SunJumpCos = 0.985f;

// A sky that was replaced, set up anew or put to another time of day. What moves gradually is not.
bool IsAnotherSky(const IblBakeInputs& A, const IblBakeInputs& B) {
    return glm::dot(A.DirectionToSun, B.DirectionToSun) < SunJumpCos || A.SkyTextureBindless != B.SkyTextureBindless ||
        A.SkyYawRadians != B.SkyYawRadians || A.SkyAtmosphere.has_value() != B.SkyAtmosphere.has_value() ||
        A.SampleCount != B.SampleCount || A.CubeSizes != B.CubeSizes;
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

template <typename PushType>
void DrawBake(
    rhi::CommandList& Command,
    rhi::GraphicsPipelineHandle Pipeline,
    const rhi::RenderAttachment& Target,
    u32 Dimension,
    const PushType& Push
) {
    rhi::RenderingInfo Info{};
    Info.RenderAreaWidth = Dimension;
    Info.RenderAreaHeight = Dimension;
    Info.ColorAttachments.push_back(Target);
    Command.BeginRendering(Info);
    DrawFullscreen(Command, Pipeline, Dimension, Dimension, Push);
    Command.EndRendering();
}

template <typename PushType>
void DrawBakeOnCubeFaces(
    rhi::CommandList& Command,
    rhi::GraphicsPipelineHandle Pipeline,
    rhi::TextureHandle Cube,
    u32 Mip,
    u32 MipDimension,
    PushType Push
) {
    for (u32 Face = 0; Face < 6u; ++Face) {
        Push.FaceIndex = Face;
        const rhi::RenderAttachment Target{
            .Texture = Cube,
            .ClearOnLoad = false,
            .UseSubresource = true,
            .MipLevel = Mip,
            .ArrayLayer = Face,
        };
        DrawBake(Command, Pipeline, Target, MipDimension, Push);
    }
}

SkyAtmospherePushConstants MakeSkyPush(
    const IblState& Ibl,
    const IblBakeInputs& Inputs,
    const RenderSkyAtmosphereSettings& Atmosphere
) {
    const RenderSkyColorFactors& Colors = Atmosphere.Colors;
    return SkyAtmospherePushConstants{
        .LightDirection = core::Vec4{Inputs.DirectionToSun, 0.0f},
        .GroundColor = core::Vec4{Inputs.GroundColor, 1.0f},
        .HazeScale = Atmosphere.HazeScale,
        .CameraRadiusKm = Inputs.CameraRadiusKm,
        .TransmittanceBindless = Ibl.SkyTransmittance.BindlessIndex,
        .MultiScatteringBindless = Ibl.SkyMultiScattering.BindlessIndex,
        .SkyTableBindless = Ibl.SkyTable.BindlessIndex,
        .AirTableBindless = Ibl.AirTable.BindlessIndex,
        .ZenithFactor = core::Vec4{Colors.ZenithFactor, 0.0f},
        .HorizonFactor = core::Vec4{Colors.HorizonFactor, 0.0f},
        .TowardSunFactor = core::Vec4{Colors.TowardSunFactor, 0.0f},
    };
}

SkyCubePushConstants MakeSkyCubePush(const IblState& Ibl, const IblBakeInputs& Inputs) {
    SkyCubePushConstants Push{
        .LightDirection = core::Vec4{Inputs.DirectionToSun, 0.0f},
        .CameraRadiusKm = Inputs.CameraRadiusKm,
        .SkyTableBindless = Ibl.SkyTable.BindlessIndex,
        .Clouds = Inputs.Clouds,
    };
    // The texture can be newer than the inputs.
    Push.Clouds.NoiseBindless = Ibl.CloudNoise.BindlessIndex;
    if (!Ibl.CloudNoise.IsValid()) {
        Push.Clouds.Cover = 0.0f;
    }
    return Push;
}

IblBakePushConstants MakeSkyLightPush(
    IblBakeMode Mode,
    const IblState& Ibl,
    const SkyCubes& Cubes,
    const IblBakeInputs& Inputs
) {
    IblBakePushConstants Push{};
    Push.Mode = static_cast<u32>(Mode);
    Push.SourceCubeBindless = Cubes.Sky.BindlessIndex;
    Push.SampleCount = Inputs.SampleCount;
    Push.PanoramaCubeDimension = Inputs.HasSkyTexture() ? Inputs.CubeSizes.SkyDimension : 0u;
    if (Inputs.SkyAtmosphere) {
        Push.SkyTableBindless = Ibl.SkyTable.BindlessIndex;
    }
    return Push;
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
        RecreateBakedTexture(Ibl.SkyTable, SkyTableDescription(SkyTableWidth, SkyTableHeight, "SkyTable")) &&
        RecreateBakedTexture(
               Ibl.AirTable,
               SkyTableDescription(AirTableWidth * AirTableSlices, AirTableHeight, "AirTable")
        );
}

IblBakeInputs Renderer::ImplState::GatherIblBakeInputs(const core::Vec3& SafeSunDirection) {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    IblBakeInputs Inputs{
        .DirectionToSun = SafeSunDirection,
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
        const u32 Towers = Environment.CloudCover > 0.0f && Assets != nullptr
            ? AssetCache.ResolveTexture(*Assets, core::CloudTowersTexture, true)
            : rhi::Device::InvalidBindlessIndex;
        Inputs.Clouds = MakeClouds(Environment, SafeSunDirection, Towers);
    } else if (!Environment.SkyTexturePath.empty() && Assets != nullptr) {
        Inputs.SkyTextureBindless = AssetCache.ResolveTexture(*Assets, Environment.SkyTexturePath, true);
    }
    Inputs.CubeSizes = Inputs.HasSkyTexture() ? PanoramaSkyCubes(Advanced.SkyPanoramaCubeResolution)
                                              : GradientSkyCubes(Advanced.SkyGradientCubeResolution);
    return Inputs;
}

bool Renderer::ImplState::EnsureSkyCubes(SkyCubes& Cubes, const SkyCubeSizes& Sizes) {
    if (Cubes.Sizes == Sizes) {
        return true;
    }
    Cubes.Sizes = SkyCubeSizes{};
    if (!RecreateBakedTexture(Cubes.Sky, BakedCubeDescription(Sizes.SkyDimension, Sizes.SkyMips, "IblSkyCubemap")) ||
        !RecreateBakedTexture(
            Cubes.Irradiance,
            BakedCubeDescription(IrradianceCubeDimension, 1, "IblIrradianceCubemap")
        ) ||
        !RecreateBakedTexture(
            Cubes.Prefiltered,
            BakedCubeDescription(Sizes.PrefilterDimension, PrefilterCubeMips, "IblPrefilteredCubemap")
        )) {
        return false;
    }
    Cubes.Sizes = Sizes;
    return true;
}

void Renderer::ImplState::RefreshSkyLight(const core::Vec3& SafeSunDirection) {
    const IblBakeInputs Inputs = GatherIblBakeInputs(SafeSunDirection);
    const bool AtOnce = !Ibl.BakedFrom || !CameraHistory.HasPreviousCamera || IsAnotherSky(*Ibl.BakedFrom, Inputs);
    if (!Ibl.Refresh || AtOnce) {
        if (!Ibl.Refresh && Ibl.BakedFrom && GiveTheSameSky(*Ibl.BakedFrom, Inputs)) {
            return;
        }
        Ibl.Refresh = SkyRefresh{.Inputs = Inputs};
    }
    PLANA_PROFILE_SCOPE("Renderer::RefreshSkyLight");
    SkyRefresh& Refresh = *Ibl.Refresh;
    const u32 Drawn = 1u - Ibl.ShownCubes;
    if (!EnsureSkyCubes(Ibl.Cubes[Drawn], Refresh.Inputs.CubeSizes)) {
        Ibl.Refresh.reset();
        return;
    }
    const u32 EndStep = AtOnce ? SkyRefreshSteps : Refresh.Step + 1u;
    const bool Recorded = RhiDevice.RecordBeforeFrame([&](rhi::CommandList& Command) {
        if (!Ibl.BrdfLutBaked) {
            BakeBrdfLut(Command);
        }
        for (; Refresh.Step < EndStep; ++Refresh.Step) {
            DrawSkyRefreshStep(Command, Ibl.Cubes[Drawn], Refresh);
        }
    });
    if (!Recorded) {
        Ibl.Refresh.reset();
        return;
    }
    Ibl.BrdfLutBaked = true;
    if (Refresh.Step == SkyRefreshSteps) {
        Ibl.BakedFrom = Refresh.Inputs;
        Ibl.ShownCubes = Drawn;
        ++Ibl.FinishedRefreshes;
        Ibl.Refresh.reset();
    }
}

void Renderer::ImplState::DrawSkyRefreshStep(
    rhi::CommandList& Command,
    const SkyCubes& Cubes,
    const SkyRefresh& Refresh
) {
    const IblBakeInputs& Inputs = Refresh.Inputs;
    if (Refresh.Step == 0u) {
        Ibl.TablesRadiusKm.reset();
        if (Inputs.SkyAtmosphere) {
            BakeSkyTables(Command, Inputs, *Inputs.SkyAtmosphere);
            Ibl.TablesRadiusKm = Inputs.CameraRadiusKm;
        }
        if (Inputs.Clouds.Cover > 0.0f) {
            BakeCloudNoiseIfNeeded(Command);
        }
        BakeSkyCube(Command, Cubes, Inputs);
    } else if (Refresh.Step == 1u) {
        BakeIrradiance(Command, Cubes, Inputs);
    } else {
        BakePrefilteredMip(Command, Cubes, Inputs, Refresh.Step - 2u);
    }
}

GpuClouds Renderer::ImplState::MakeClouds(
    const RenderEnvironmentSettings& Environment,
    const core::Vec3& DirectionToSun,
    u32 TowersBindless
) const {
    if (Environment.CloudCover <= 0.0f || !Environment.SkyAtmosphere) {
        return {};
    }
    const RenderSkyAtmosphereSettings& Atmosphere = *Environment.SkyAtmosphere;
    const core::WorldPosition64& Camera = ActiveScene.Camera.WorldOrigin;
    static_assert(CloudTileKm * 1000u == interop::CloudPatternPeriodM);
    // The pattern moves with the wind, so the camera moves against it.
    const auto PlaceInPattern = [](f64 CameraM, f32 TravelM) {
        const f64 Tiles = (CameraM - static_cast<f64>(TravelM)) * 0.001 / static_cast<f64>(CloudTileKm);
        return static_cast<f32>(Tiles - std::floor(Tiles));
    };
    const auto SunAt = [&](f32 HeightKm) {
        return Atmosphere.Colors.SunlightFactor *
            LightThroughAtmosphere(Atmosphere.HazeScale, GroundRadiusKm + HeightKm, DirectionToSun.y);
    };
    return GpuClouds{
        .SunOnLayer = SunAt(CloudHeightKm),
        .Cover = Environment.CloudCover,
        .SunOnTowerFeet = SunAt(0.5f),
        .TowersBindless = TowersBindless,
        .SunOnTowerTops = SunAt(CloudTowerHeightKm),
        .AirTableBindless = Ibl.AirTable.BindlessIndex,
        .PatternOffset =
            {PlaceInPattern(Camera.X, ActiveScene.Weather.CloudTravelM.x),
             PlaceInPattern(Camera.Z, ActiveScene.Weather.CloudTravelM.z)},
        .NoiseBindless = Ibl.CloudNoise.BindlessIndex,
    };
}

void Renderer::ImplState::BakeCloudNoiseIfNeeded(rhi::CommandList& Command) {
    if (Ibl.CloudNoise.IsValid()) {
        return;
    }
    const core::Result<SampledTexture> Created = CreateSampledTexture(
        RhiDevice,
        EnsureMaterialSampler(1),
        rhi::TextureDescription{
            .Width = CloudNoiseDimension,
            .Height = CloudNoiseDimension,
            .MipLevels = CloudNoiseMips,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "CloudNoise",
        },
        {}
    );
    if (!Created) {
        PLANA_LOG_ERROR("CloudNoise: {}", Created.error().Message);
        return;
    }
    Ibl.CloudNoise = *Created;
    const rhi::TextureHandle Noise = Ibl.CloudNoise.Texture;
    Command.TextureTransition(Noise, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    for (u32 Mip = 0; Mip < CloudNoiseMips; ++Mip) {
        const SkyAtmospherePushConstants Push{.NoiseOctaves = CloudNoiseMips - Mip};
        const rhi::RenderAttachment Target{
            .Texture = Noise,
            .ClearOnLoad = false,
            .UseSubresource = true,
            .MipLevel = Mip,
        };
        DrawBake(Command, Pipelines.CloudNoisePipeline, Target, CloudNoiseDimension >> Mip, Push);
    }
    Command.TextureTransition(Noise, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

void Renderer::ImplState::BakeSkyTables(
    rhi::CommandList& Command,
    const IblBakeInputs& Inputs,
    const RenderSkyAtmosphereSettings& Atmosphere
) {
    const SkyAtmospherePushConstants Push = MakeSkyPush(Ibl, Inputs, Atmosphere);
    const auto Draw = [&](const SampledTexture& Table, rhi::GraphicsPipelineHandle Pipeline, u32 Width, u32 Height) {
        Command.TextureTransition(Table.Texture, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
        rhi::RenderingInfo Info{};
        Info.RenderAreaWidth = Width;
        Info.RenderAreaHeight = Height;
        Info.ColorAttachments.push_back(rhi::RenderAttachment{.Texture = Table.Texture, .ClearOnLoad = false});
        Command.BeginRendering(Info);
        DrawFullscreen(Command, Pipeline, Width, Height, Push);
        Command.EndRendering();
        Command.TextureTransition(Table.Texture, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
    };
    // Each table reads the ones before it.
    Draw(Ibl.SkyTransmittance, Pipelines.SkyTransmittancePipeline, 256, 64);
    Draw(Ibl.SkyMultiScattering, Pipelines.SkyMultiScatteringPipeline, 32, 32);
    Draw(Ibl.SkyTable, Pipelines.SkyTablePipeline, SkyTableWidth, SkyTableHeight);
    Draw(Ibl.AirTable, Pipelines.AirTablePipeline, AirTableWidth * AirTableSlices, AirTableHeight);
}

void Renderer::ImplState::BakeSkyCube(rhi::CommandList& Command, const SkyCubes& Cubes, const IblBakeInputs& Inputs) {
    IblBakePushConstants Push{};
    Push.Mode = static_cast<u32>(IblBakeMode::Sky);
    Push.SunDirectionAndRoughness = core::Vec4{Inputs.DirectionToSun, 0.0f};
    Push.SunLit = Inputs.SunLit ? 1u : 0u;
    Push.ZenithColor = core::Vec4{Inputs.SkyZenithColor, 1.0f};
    Push.HorizonColor = core::Vec4{Inputs.SkyHorizonColor, 1.0f};
    Push.GroundColor = core::Vec4{Inputs.GroundColor, 1.0f};
    Push.SourceCubeBindless = Cubes.Sky.BindlessIndex;
    Push.SampleCount = 1;
    Push.SkyTextureBindless = Inputs.SkyTextureBindless;
    Push.SkyYawRadians = Inputs.SkyYawRadians;

    const rhi::TextureHandle Cube = Cubes.Sky.Texture;
    Command.TextureTransition(Cube, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    for (u32 Mip = 0; Mip < Inputs.CubeSizes.SkyMips; ++Mip) {
        const u32 MipDimension = std::max(1u, Inputs.CubeSizes.SkyDimension >> Mip);
        Push.PanoramaCubeDimension = MipDimension;
        if (Inputs.SkyAtmosphere) {
            DrawBakeOnCubeFaces(
                Command,
                Pipelines.SkyCubePipeline,
                Cube,
                Mip,
                MipDimension,
                MakeSkyCubePush(Ibl, Inputs)
            );
        } else {
            DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Cube, Mip, MipDimension, Push);
        }
    }
    Command.TextureTransition(Cube, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

void Renderer::ImplState::BakeIrradiance(
    rhi::CommandList& Command,
    const SkyCubes& Cubes,
    const IblBakeInputs& Inputs
) {
    IblBakePushConstants Push = MakeSkyLightPush(IblBakeMode::Irradiance, Ibl, Cubes, Inputs);
    const rhi::TextureHandle Irradiance = Cubes.Irradiance.Texture;
    Command.TextureTransition(Irradiance, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Irradiance, 0, IrradianceCubeDimension, Push);
    Command.TextureTransition(Irradiance, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

// The mips are drawn in order. The cube is ready to be read after the last one.
void Renderer::ImplState::BakePrefilteredMip(
    rhi::CommandList& Command,
    const SkyCubes& Cubes,
    const IblBakeInputs& Inputs,
    u32 Mip
) {
    IblBakePushConstants Push = MakeSkyLightPush(IblBakeMode::Prefilter, Ibl, Cubes, Inputs);
    const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
    Push.SunDirectionAndRoughness = core::Vec4{Inputs.DirectionToSun, Roughness};
    const rhi::TextureHandle Prefiltered = Cubes.Prefiltered.Texture;
    if (Mip == 0u) {
        Command.TextureTransition(Prefiltered, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    }
    const u32 MipDimension = std::max(1u, Inputs.CubeSizes.PrefilterDimension >> Mip);
    DrawBakeOnCubeFaces(Command, Pipelines.IblCubeBakePipeline, Prefiltered, Mip, MipDimension, Push);
    if (Mip + 1u == PrefilterCubeMips) {
        Command.TextureTransition(Prefiltered, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
    }
}

void Renderer::ImplState::BakeBrdfLut(rhi::CommandList& Command) {
    IblBakePushConstants Push{};
    Push.Mode = static_cast<u32>(IblBakeMode::BrdfLut);
    Push.SampleCount = 128;
    const rhi::TextureHandle Lut = Ibl.BrdfLut.Texture;
    Command.TextureTransition(Lut, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
    const rhi::RenderAttachment Target{.Texture = Lut, .ClearOnLoad = false};
    DrawBake(Command, Pipelines.IblBrdfLutPipeline, Target, BrdfLutDimension, Push);
    Command.TextureTransition(Lut, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
}

}  // namespace plana::render
