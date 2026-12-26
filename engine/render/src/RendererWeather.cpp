#include "RendererState.h"

namespace plana::render {

namespace {

constexpr u32 SkyCoverTexels = 2048;
constexpr f32 SkyCoverHalfWidthM = 64.0f;
constexpr f32 SkyCoverAboveM = 150.0f;
constexpr f32 SkyCoverBelowM = 100.0f;
constexpr f64 SkyCoverStepM = 8.0;
// Doors and other things that move change the cover without a word, so the map is drawn again this often.
constexpr u64 SkyCoverMaxAgeFrames = 8;
constexpr f32 MaxFallSlope = 0.6f;

[[nodiscard]] core::Vec3 SkyCoverFallFor(const RenderWeatherSettings& Weather) {
    const core::Vec3 Velocity =
        Weather.SnowMmPerHour > Weather.RainMmPerHour ? Weather.SnowVelocityMps : Weather.RainVelocityMps;
    core::Vec2 Slope{Velocity.x, Velocity.z};
    Slope /= std::max(-Velocity.y, 0.1f);
    if (const f32 Steepness = glm::length(Slope); Steepness > MaxFallSlope) {
        Slope *= MaxFallSlope / Steepness;
    }
    return glm::normalize(core::Vec3{Slope.x, -1.0f, Slope.y});
}

[[nodiscard]] core::WorldPosition64 SkyCoverCenterFor(const core::WorldPosition64& Camera) {
    const auto Snap = [](f64 Value) {
        return std::floor((Value / SkyCoverStepM) + 0.5) * SkyCoverStepM;
    };
    return {Snap(Camera.X), Snap(Camera.Y), Snap(Camera.Z)};
}

struct DropLayer {
    const char* PassName;
    f32 BoxM;
    u32 MostDrops;
    u32 MostFlakes;
    // Far away, one of them stands for the many that a pixel cannot tell apart.
    f32 RainRadiusM;
    f32 SnowRadiusM;
    f32 SandRadiusM;
    f32 NearestRainM;
    f32 NearestSnowM;
};

constexpr std::array<DropLayer, 2> DropLayers{{
    {.PassName = "PrecipitationNearPass",
     .BoxM = 16.0f,
     .MostDrops = 45000,
     .MostFlakes = 40000,
     .RainRadiusM = 0.0014f,
     .SnowRadiusM = 0.0045f,
     .SandRadiusM = 0.0016f,
     .NearestRainM = 1.2f,
     .NearestSnowM = 1.2f},
    {.PassName = "PrecipitationFarPass",
     .BoxM = 64.0f,
     .MostDrops = 80000,
     .MostFlakes = 80000,
     .RainRadiusM = 0.005f,
     .SnowRadiusM = 0.02f,
     .SandRadiusM = 0.008f,
     .NearestRainM = 7.0f,
     .NearestSnowM = 7.0f},
}};
// As Precipitation.slang draws them: the bolt itself and its branches.
constexpr u32 LightningSegments = 64 + (5 * 16);
constexpr f32 SplashBoxM = 24.0f;
constexpr u32 MostSplashes = 5000;
constexpr f32 MostRainMmPerHour = 40.0f;
constexpr f32 MostSnowMmPerHour = 8.0f;
constexpr f32 MostDustPerM = 0.07f;

[[nodiscard]] u32 DropCountFor(u32 MostDrops, f32 Amount, f32 MostAmount) {
    return static_cast<u32>(static_cast<f32>(MostDrops) * std::sqrt(std::clamp(Amount / MostAmount, 0.0f, 1.0f)));
}

}  // namespace

bool Renderer::ImplState::PrepareSkyCover(const FrameState& F, GpuSceneGlobals& Globals) {
    if (!Weather.SkyCover.IsValid() &&
        !Weather.SkyCover.Create(
            RhiDevice,
            rhi::TextureDescription{
                .Width = SkyCoverTexels,
                .Height = SkyCoverTexels,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "SkyCover",
            },
            LinearClampSampler
        )) {
        PLANA_LOG_ERROR("The sky cover map could not be created");
        return false;
    }
    const core::WorldPosition64 Center = SkyCoverCenterFor(F.Camera.WorldOrigin);
    const core::Vec3 Fall = SkyCoverFallFor(ActiveScene.Weather);
    constexpr f32 SameFallCosine = 0.9999f;
    const bool Outdated = !Weather.SkyCoverDrawn || Center.OffsetFrom(Weather.SkyCoverCenter) != core::DVec3{0.0} ||
        glm::dot(Fall, Weather.SkyCoverFall) < SameFallCosine || AssetCache.GetLastFrameUploadedBytes() > 0u ||
        RenderedFrames - Weather.SkyCoverFrame >= SkyCoverMaxAgeFrames;
    if (Outdated) {
        Weather.DrawsSkyCover = true;
        Weather.SkyCoverDrawn = true;
        Weather.SkyCoverFrame = RenderedFrames;
        Weather.SkyCoverCenter = Center;
        Weather.SkyCoverFall = Fall;
    }
    const core::Vec3 CenterFromCamera = Weather.SkyCoverCenter.ToCameraRelative(F.Camera.WorldOrigin);
    const core::Mat4 View =
        glm::lookAtRH(CenterFromCamera, CenterFromCamera + Weather.SkyCoverFall, core::Axis::Forward);
    const core::Mat4 Projection = glm::orthoRH_ZO(
        -SkyCoverHalfWidthM,
        SkyCoverHalfWidthM,
        -SkyCoverHalfWidthM,
        SkyCoverHalfWidthM,
        -SkyCoverAboveM,
        SkyCoverBelowM
    );
    Weather.SkyCoverViewProj = Projection * View;
    Globals.SkyCoverViewProj = Weather.SkyCoverViewProj;
    Globals.SkyCoverBindless = Weather.SkyCover.GetIndexForGpuTable();
    Globals.SkyCoverWidthM = 2.0f * SkyCoverHalfWidthM;
    Globals.SkyCoverDepthM = SkyCoverAboveM + SkyCoverBelowM;
    return true;
}

bool Renderer::ImplState::PrepareWeather(const FrameState& F, GpuSceneGlobals& Globals) {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const f32 LevelSunlight =
        Environment.SunIntensity * std::max(F.DirectionToSun.y, 0.0f) * std::numbers::inv_pi_v<f32>;
    Globals.CloudSunlightAndCover = core::Vec4{Environment.SunColor * LevelSunlight, Environment.GetClosedCloudShare()};
    Globals.CloudTransmittance = Environment.CloudTransmittance;
    const f32 CloudLuminance = glm::dot(Environment.CloudColor, core::Vec3{0.2126f, 0.7152f, 0.0722f});
    Globals.CloudColor = core::Vec4{Environment.CloudColor / std::max(CloudLuminance, 1.0e-3f), 0.0f};
    const core::Vec3 CloudTravelKm = ActiveScene.Weather.CloudTravelM * 0.001f;
    Globals.CloudTravelKm = core::Vec4{CloudTravelKm.x, CloudTravelKm.z, 0.0f, 0.0f};
    Globals.GroundWetness = ActiveScene.Weather.GroundWetness;
    Globals.PuddleFill = ActiveScene.Weather.PuddleFill;
    Globals.SnowCover = ActiveScene.Weather.SnowCover;
    Globals.RainMmPerHour = ActiveScene.Weather.RainMmPerHour;
    Globals.LightningDirectionAndLight = core::Vec4{
        ActiveScene.Weather.LightningDirection,
        ActiveScene.Weather.LightningIlluminance * std::numbers::inv_pi_v<f32>,
    };

    Globals.WeatherWindMps = core::Vec4{ActiveScene.Weather.WindVelocityMps, 0.0f};

    Weather.DrawsSkyCover = false;
    if (!ActiveScene.Weather.StopsAtRoofs()) {
        Weather.SkyCoverDrawn = false;
        return true;
    }
    return PrepareSkyCover(F, Globals);
}

void Renderer::ImplState::ReadSkyCover(RenderGraph::PassBuilder& Builder) {
    if (Weather.SkyCoverDrawn) {
        Builder.ReadTexture(Weather.SkyCover);
    }
}

void Renderer::ImplState::AddSkyCoverPass(const FrameState& F) {
    if (!Weather.DrawsSkyCover) {
        return;
    }
    Graph.AddPass(
        "SkyCoverPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepth(Weather.SkyCover);
            ReadIndirectDraws(F, Builder);
            ShadowPushConstants Push = ReadShadowGeometry(F, Builder);
            Push.LightViewProj = Weather.SkyCoverViewProj;
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const ShadowPushConstants& Push) {
            PassCommand.SetSceneViewport(SkyCoverTexels, SkyCoverTexels);
            DrawIndirectBucket(
                PassCommand,
                F,
                Pipelines.CsmShadowDepthOnlyPipeline,
                Push,
                interop::IndirectBucketSkyCover
            );
            DrawIndirectBucket(
                PassCommand,
                F,
                Pipelines.CsmShadowPipeline,
                Push,
                interop::IndirectBucketFragmentSkyCover
            );
        }
    );
}

void Renderer::ImplState::AddPrecipitationPasses(FrameState& F) {
    if (F.Camera.Orthographic || F.RawVisualizationMode) {
        return;
    }
    const RenderWeatherSettings& Falling = ActiveScene.Weather;
    // Most lightning stays inside the clouds; only some of it reaches the ground.
    const bool StrikesGround = Falling.LightningIlluminance > 0.0f && Falling.LightningSeed % 5u < 2u;
    AddPrecipitationPass(
        F,
        "LightningPass",
        PrecipitationPushConstants{
            .TravelAndBoxM = core::Vec4{Falling.LightningDirection, Falling.LightningDistanceM},
            .Shape = PrecipitationLightning,
            .RadiusM = 0.6f,
            .Opacity = std::min(Falling.LightningIlluminance, 1.0f),
            .Seed = Falling.LightningSeed,
        },
        StrikesGround ? LightningSegments : 0u
    );
    AddPrecipitationPass(
        F,
        "PrecipitationSplashPass",
        PrecipitationPushConstants{
            .TravelAndBoxM = core::Vec4{Falling.RainTravelM, SplashBoxM},
            .VelocityAndStreakSec = core::Vec4{Falling.RainVelocityMps, 0.0f},
            .Shape = PrecipitationSplash,
            .RadiusM = 0.03f,
            .Opacity = 0.6f,
        },
        DropCountFor(MostSplashes, Falling.RainMmPerHour, MostRainMmPerHour)
    );
    for (const DropLayer& Layer : DropLayers) {
        AddPrecipitationPass(
            F,
            Layer.PassName,
            PrecipitationPushConstants{
                .TravelAndBoxM = core::Vec4{Falling.RainTravelM, Layer.BoxM},
                .VelocityAndStreakSec = core::Vec4{Falling.RainVelocityMps, 1.0f / 48.0f},
                .RadiusM = Layer.RainRadiusM,
                .Opacity = 0.5f,
                .NearestM = Layer.NearestRainM,
            },
            DropCountFor(Layer.MostDrops, Falling.RainMmPerHour, MostRainMmPerHour)
        );
        AddPrecipitationPass(
            F,
            Layer.PassName,
            PrecipitationPushConstants{
                .TravelAndBoxM = core::Vec4{Falling.SnowTravelM, Layer.BoxM},
                .VelocityAndStreakSec = core::Vec4{Falling.SnowVelocityMps, 1.0f / 90.0f},
                .Shape = PrecipitationSnow,
                .RadiusM = Layer.SnowRadiusM,
                .Opacity = 0.95f,
                .NearestM = Layer.NearestSnowM,
            },
            DropCountFor(Layer.MostFlakes, Falling.SnowMmPerHour, MostSnowMmPerHour)
        );
        AddPrecipitationPass(
            F,
            Layer.PassName,
            PrecipitationPushConstants{
                .TravelAndBoxM = core::Vec4{Falling.AirTravelM, Layer.BoxM},
                .VelocityAndStreakSec = core::Vec4{Falling.WindVelocityMps, 1.0f / 120.0f},
                .Shape = PrecipitationSand,
                .RadiusM = Layer.SandRadiusM,
                .Opacity = 0.7f,
                .NearestM = Layer.NearestSnowM,
            },
            DropCountFor(Layer.MostFlakes, Falling.DustDensityPerM, MostDustPerM)
        );
    }
}

void Renderer::ImplState::AddPrecipitationPass(
    FrameState& F,
    const char* PassName,
    const PrecipitationPushConstants& Settings,
    u32 DropCount
) {
    if (DropCount == 0u) {
        return;
    }
    Graph.AddPass(
        PassName,
        [&](RenderGraph::PassBuilder& Builder) {
            PrecipitationPushConstants Push = Settings;
            Push.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
            Builder.WriteOverColor(*F.ResolvedHdr);
            WriteReactive(F, Builder);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            ReadShadowMaps(F, Builder);
            ReadSkyCover(Builder);
            if (VolumetricFog.FogActive) {
                Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            return Push;
        },
        [this, &F, DropCount](rhi::CommandList& PassCommand, const PrecipitationPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.PrecipitationPipeline);
            PassCommand.PushConstants(Pipelines.PrecipitationPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(DropCount * 6u, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

}  // namespace plana::render
