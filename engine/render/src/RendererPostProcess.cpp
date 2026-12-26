#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::CreateBloomChain(
    BloomChainTargets& Chain,
    std::string_view DebugPrefix,
    u32 ViewWidth,
    u32 ViewHeight
) {
    for (u32 Index = 0; Index < MaxBloomMips; ++Index) {
        const u32 MipW = std::max(1u, ViewWidth >> (Index + 1u));
        const u32 MipH = std::max(1u, ViewHeight >> (Index + 1u));
        if (Index > 0u && std::min(MipW, MipH) < 4u) {
            break;
        }
        const auto Create = [&](GraphTexture& Target, const char* Direction) {
            return Target.Create(
                RhiDevice,
                rhi::TextureDescription{
                    .Width = MipW,
                    .Height = MipH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = std::string(DebugPrefix) + Direction + std::to_string(Index),
                },
                LinearClampSampler
            );
        };
        if (!Create(Chain.Down[Index], "DownMip") || !Create(Chain.Up[Index], "UpMip")) {
            break;
        }
        Chain.MipSize[Index] = core::Vec2{static_cast<f32>(MipW), static_cast<f32>(MipH)};
        Chain.MipCount = Index + 1u;
    }
}

void Renderer::ImplState::AddTaaPass(FrameState& F) {
    if (F.PostSettings.AntiAliasing != AntiAliasingMode::Taa) {
        Targets.TaaHistoryFrames = 0;
        return;
    }
    const u32 CurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
    const u32 PreviousIndex = 1u - CurrentIndex;
    const u32 HistoryFrames = Targets.TaaHistoryFrames;

    AddFullscreenPass(
        "TaaResolvePass",
        Pipelines.TaaPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            TaaPushConstants Push{};
            Push.CurrentHdrBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.PreviousHistoryBindless = Builder.ReadTexture(Targets.TaaHistory[PreviousIndex]);
            Push.VelocityBindless = Builder.ReadTexture(Targets.Velocity);
            Push.DepthBindless = Builder.ReadTexture(*F.ViewportDepth);
            Push.HistoryFrames = HistoryFrames;
            Push.InverseResolution = F.InverseViewSize;
            Push.CurrentWeight = F.PostSettings.Advanced.TaaCurrentWeight;
            Push.MotionCurrentWeight = F.PostSettings.Advanced.TaaMotionCurrentWeight;
            Push.HistoryClampScale = F.PostSettings.Advanced.TaaHistoryClampScale;
            Push.ReactiveBindless = F.ParticleReactive != nullptr ? Builder.ReadTexture(*F.ParticleReactive)
                                                                  : rhi::Device::InvalidBindlessIndex;
            Push.ReactiveCurrentWeight = F.PostSettings.TaaReactiveCurrentWeight;
            Builder.WriteOverColor(Targets.TaaHistory[CurrentIndex]);
            return Push;
        }
    );

    ++Targets.TaaHistoryFrames;
    F.ResolvedHdr = &Targets.TaaHistory[CurrentIndex];
}

void Renderer::ImplState::AddDepthOfFieldPass(FrameState& F) {
    const RenderDepthOfFieldSettings& DofSettings = F.PostSettings.DepthOfField;
    if (!DofSettings.Enabled || F.Camera.Orthographic) {
        return;
    }
    LastStats.DepthOfFieldRendered = true;

    const f32 SensorHeightM = std::max(DofSettings.SensorHeightMm, 1.0f) * 0.001f;
    const f32 FocalLengthM = (SensorHeightM * 0.5f) / std::max(std::tan(F.Camera.FovYRadians * 0.5f), 1e-3f);
    const f32 FocusDistanceM = std::max(DofSettings.FocusDistanceM, FocalLengthM + 0.01f);
    const f32 ApertureDiameterM = FocalLengthM / std::max(DofSettings.ApertureFStop, 0.1f);
    AddFullscreenPass(
        "BokehDepthOfFieldPass",
        Pipelines.DofPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            DofPushConstants Push{};
            Push.InverseResolution = F.InverseViewSize;
            Push.NearPlane = F.Camera.NearPlane;
            Push.FarPlane = F.Camera.FarPlane;
            Push.FocusDistance = FocusDistanceM;
            Push.CocPixelScale =
                (ApertureDiameterM * FocalLengthM / (FocusDistanceM - FocalLengthM)) / SensorHeightM * F.ViewSize.y;
            Push.MaxCocRadiusPixels = std::clamp(
                DofSettings.MaxCocRadiusPixels * F.ViewSize.y / std::max(1.0f, DofSettings.ReferenceHeightPixels),
                1.0f,
                32.0f
            );
            Push.RadiusStepScale = std::max(1.0f, Push.MaxCocRadiusPixels / 12.0f);
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            Builder.WriteOverColor(Targets.DofColor);
            return Push;
        }
    );
    F.ResolvedHdr = &Targets.DofColor;
}

void Renderer::ImplState::AddMotionBlurPass(FrameState& F) {
    const RenderMotionBlurSettings& BlurSettings = F.PostSettings.MotionBlur;
    if (!BlurSettings.Enabled || BlurSettings.ShutterFraction <= 0.0f) {
        return;
    }

    LastStats.MotionBlurRendered = true;

    AddFullscreenPass(
        "MotionBlurPass",
        Pipelines.MotionBlurPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            MotionBlurPushConstants Push{};
            Push.SampleCount = std::clamp(BlurSettings.SampleCount, 2u, 32u);
            Push.Resolution = F.ViewSize;
            Push.InverseResolution = F.InverseViewSize;
            Push.NearPlane = F.Camera.NearPlane;
            Push.FarPlane = F.Camera.FarPlane;
            Push.Orthographic = F.Camera.Orthographic ? 1u : 0u;
            Push.ShutterFraction = BlurSettings.ShutterFraction;
            Push.MaxRadiusPixels = std::clamp(
                BlurSettings.MaxRadiusPixels * F.ViewSize.y / std::max(1.0f, BlurSettings.ReferenceHeightPixels),
                1.0f,
                64.0f
            );
            Push.FrameIndex = static_cast<u32>(TemporalFrame() % 1024ULL);
            Push.SoftDepthExtentM = std::max(F.PostSettings.Advanced.MotionBlurDepthExtentM, 0.001f);
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.VelocityBindless = Builder.ReadTexture(Targets.Velocity);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            Builder.WriteOverColor(Targets.MotionBlurColor);
            return Push;
        }
    );
    F.ResolvedHdr = &Targets.MotionBlurColor;
}

void Renderer::ImplState::AddLocalExposurePasses(FrameState& F) {
    const RenderAdvancedSettings& Advanced = F.PostSettings.Advanced;
    const bool KeepsContrast =
        Advanced.LocalExposureHighlightContrastScale >= 1.0f && Advanced.LocalExposureShadowContrastScale >= 1.0f;
    if (F.RawVisualizationMode || !F.PostSettings.AutoExposureEnabled || KeepsContrast) {
        return;
    }

    F.RunLocalExposure = true;
    const LocalExposurePushConstants Shared{
        .HighlightContrastScale = Advanced.LocalExposureHighlightContrastScale,
        .ShadowContrastScale = Advanced.LocalExposureShadowContrastScale,
        .SurroundingsFraction = Advanced.LocalExposureSurroundingsFraction,
        .MinExposureEv =
            std::min(F.PostSettings.AutoExposureMinCompensationEv, F.PostSettings.AutoExposureMaxCompensationEv),
        .MaxExposureEv = F.PostSettings.AutoExposureMaxCompensationEv,
    };
    AddComputePass(
        "LocalExposureBuildPass",
        Pipelines.LocalExposureBuildPipeline,
        core::UVec3{LocalExposureGridSize[0], LocalExposureGridSize[1], 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            LocalExposurePushConstants Push = Shared;
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.ExposureBufferBindless = Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
            Push.LuminanceGridBindless = Builder.WriteBuffer(AutoExposure.LuminanceGridBuffer);
            return Push;
        }
    );
    AddComputePass(
        "LocalExposureResolvePass",
        Pipelines.LocalExposureResolvePipeline,
        core::UVec3{
            (LocalExposureGridSize[0] + 7u) / 8u,
            (LocalExposureGridSize[1] + 7u) / 8u,
            LocalExposureGridSize[2]
        },
        [&](RenderGraph::PassBuilder& Builder) {
            LocalExposurePushConstants Push = Shared;
            Push.LuminanceGridBindless = Builder.ReadBuffer(AutoExposure.LuminanceGridBuffer);
            Push.ExposureBufferBindless = Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
            Push.OffsetGridBindless = Builder.WriteBuffer(AutoExposure.ExposureOffsetGridBuffer);
            return Push;
        }
    );
}

void Renderer::ImplState::AddExposurePasses(FrameState& F) {
    const bool ForceInstant = !AutoExposure.ExposureInitialized || F.PostSettings.ForceInstantExposure;
    const f32 FrameDeltaSec = std::clamp(ActiveScene.DeltaSec, 1.0f / 240.0f, 0.25f);

    AddComputePass(
        "LuminanceHistogramPass",
        Pipelines.HistogramBuildPipeline,
        core::UVec3{(F.ViewW + 15u) / 16u, (F.ViewH + 15u) / 16u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            ExposurePushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.HistogramBufferBindless = Builder.WriteBuffer(AutoExposure.LuminanceHistogramBuffer);
            Push.Width = F.ViewW;
            Push.Height = F.ViewH;
            return Push;
        }
    );

    AddComputePass(
        "ExposureAdaptationPass",
        Pipelines.ExposureAdaptPipeline,
        core::UVec3{1u, 1u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            ExposurePushConstants Push{};
            Push.HistogramBufferBindless = Builder.WriteBuffer(AutoExposure.LuminanceHistogramBuffer);
            Push.ExposureBufferBindless = Builder.WriteBuffer(AutoExposure.ExposureStateBuffer);
            Push.Width = F.ViewW;
            Push.Height = F.ViewH;
            Push.DeltaSec = FrameDeltaSec;
            Push.ExposureAdaptationPerSec = F.PostSettings.ExposureAdaptationPerSec;
            Push.TargetExposureScale = std::exp2(F.PostSettings.ExposureCompensationEv);
            Push.AutoExposureEnabled = F.PostSettings.AutoExposureEnabled ? 1u : 0u;
            Push.ManualExposureLinear = std::exp2(F.PostSettings.ExposureCompensationEv);
            Push.MinExposureScale = std::exp2(
                std::min(F.PostSettings.AutoExposureMinCompensationEv, F.PostSettings.AutoExposureMaxCompensationEv)
            );
            Push.MaxExposureScale = std::exp2(F.PostSettings.AutoExposureMaxCompensationEv);
            Push.ForceInstantAdapt = ForceInstant ? 1u : 0u;
            Push.MinMeteredLuminance = F.PostSettings.Advanced.ExposureMinMeteredRatio;
            Push.MaxMeteredLuminance =
                std::max(F.PostSettings.Advanced.ExposureMaxMeteredRatio, Push.MinMeteredLuminance);
            Push.MeteredLowFraction = F.PostSettings.Advanced.ExposureMeteredLowFraction;
            Push.MeteredHighFraction = F.PostSettings.Advanced.ExposureMeteredHighFraction;
            Push.CompensatedFraction = F.PostSettings.Advanced.ExposureCompensatedFraction;
            Push.ToneMapOperator = static_cast<u32>(F.PostSettings.ToneMapper);
            Push.ToneCurveBufferBindless = FrameBuffers.ToneCurve.GetBindlessIndex(F.RingSlot);
            Push.TonyLutBindless = LookTextures.TonyLut.BindlessIndex;
            return Push;
        }
    );
    AutoExposure.ExposureInitialized = true;
}

void Renderer::ImplState::AddBloomPasses(FrameState& F) {
    const RenderBloomSettings& BloomSettings = F.PostSettings.Bloom;
    if (!BloomSettings.Enabled) {
        return;
    }
    if (BloomSettings.IntensityScale > 0.0f && Targets.BloomChain.MipCount > 0u) {
        AddBloomChainPasses(
            F,
            Targets.BloomChain,
            F.BloomFrame,
            BloomChainRun{
                .PassPrefix = "Bloom",
                .Threshold = std::max(BloomSettings.ThresholdRatio, 0.0f),
                .SoftKnee = BloomSettings.SoftKneeRatio,
                .Scatter = BloomSettings.ScatterFraction,
                .MipCount = BloomSettings.MipCount,
            }
        );
        LastStats.BloomMipsRendered = F.BloomFrame.LevelsUsed;
    }

    if (BloomSettings.DiffusionStrength > 0.0f) {
        if (Targets.DiffusionChain.MipCount == 0u) {
            CreateBloomChain(Targets.DiffusionChain, "BloomDiffusion", F.ViewW, F.ViewH);
        }
        if (Targets.DiffusionChain.MipCount > 0u) {
            AddBloomChainPasses(
                F,
                Targets.DiffusionChain,
                F.DiffusionFrame,
                BloomChainRun{
                    .PassPrefix = "BloomDiffusion",
                    .Threshold = 0.0f,
                    .SoftKnee = 0.0f,
                    .Scatter = BloomSettings.DiffusionScatterFraction,
                    .MipCount = BloomSettings.MipCount,
                }
            );
            LastStats.BloomDiffusionMipsRendered = F.DiffusionFrame.LevelsUsed;
        }
    }
}

void Renderer::ImplState::AddBloomChainPasses(
    FrameState& F,
    BloomChainTargets& Chain,
    BloomChainFrame& Frame,
    const BloomChainRun& Run
) {
    const std::string Prefix(Run.PassPrefix);
    Frame.LevelsUsed = std::clamp(Run.MipCount, 1u, Chain.MipCount);

    const auto AddChainPass = [&](const std::string& PassName,
                                  GraphTexture& Source,
                                  GraphTexture* AddSource,
                                  GraphTexture& Target,
                                  u32 TargetLevel,
                                  const BloomPushConstants& Settings) {
        const u32 TargetW = static_cast<u32>(Chain.MipSize[TargetLevel].x);
        const u32 TargetH = static_cast<u32>(Chain.MipSize[TargetLevel].y);
        AddFullscreenPass(PassName, Pipelines.BloomPipeline, TargetW, TargetH, [&](RenderGraph::PassBuilder& Builder) {
            BloomPushConstants Push = Settings;
            Push.SourceTextureBindless = Builder.ReadTexture(Source);
            if (AddSource != nullptr) {
                Push.AddTextureBindless = Builder.ReadTexture(*AddSource);
            }
            if (Push.Step == BloomStep::Prefilter) {
                Push.ExposureBufferBindless = Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
            }
            Builder.WriteOverColor(Target);
            return Push;
        });
    };

    BloomPushConstants Prefilter{};
    Prefilter.Step = BloomStep::Prefilter;
    Prefilter.SourceTexelSize = F.InverseViewSize;
    Prefilter.Threshold = Run.Threshold;
    Prefilter.SoftKnee = Run.SoftKnee;
    AddChainPass(Prefix + "PrefilterPass", *F.ResolvedHdr, nullptr, Chain.Down[0], 0u, Prefilter);

    for (u32 Level = 1; Level < Frame.LevelsUsed; ++Level) {
        BloomPushConstants Down{};
        Down.Step = BloomStep::Downsample;
        Down.SourceTexelSize = core::Vec2{1.0f, 1.0f} / Chain.MipSize[Level - 1u];
        AddChainPass(
            Prefix + "DownsamplePass_" + std::to_string(Level),
            Chain.Down[Level - 1u],
            nullptr,
            Chain.Down[Level],
            Level,
            Down
        );
    }

    Frame.Result = &Chain.Down[0];
    for (u32 Step = 1; Step < Frame.LevelsUsed; ++Step) {
        const u32 Level = Frame.LevelsUsed - 1u - Step;
        const bool SourceIsDeepestDown = (Step == 1u);
        BloomPushConstants Up{};
        Up.Step = BloomStep::Upsample;
        Up.SourceTexelSize = core::Vec2{1.0f, 1.0f} / Chain.MipSize[Level + 1u];
        Up.Scatter = Run.Scatter;
        AddChainPass(
            Prefix + "UpsamplePass_" + std::to_string(Level),
            SourceIsDeepestDown ? Chain.Down[Level + 1u] : Chain.Up[Level + 1u],
            &Chain.Down[Level],
            Chain.Up[Level],
            Level,
            Up
        );
        Frame.Result = &Chain.Up[Level];
    }
}

namespace {

void SetColorGrading(
    ToneMapPushConstants& Push,
    const RenderColorGradingSettings& Grading,
    const LookTextureState& LookTextures
) {
    Push.ColorGradingEnabled = 1u;
    Push.ShadowTintAndPivot = core::Vec4{Grading.ShadowTint, Grading.ShadowMidPivot};
    Push.MidtoneTintAndPivot = core::Vec4{Grading.MidtoneTint, Grading.MidHighlightPivot};
    Push.HighlightTintAndSaturation = core::Vec4{Grading.HighlightTint, Grading.Saturation};
    Push.Contrast = Grading.Contrast;
    Push.LutStrength = Grading.LutStrength;
    if (LookTextures.UploadedLutSize > 0u) {
        Push.LutTextureBindless = LookTextures.ColorLut.BindlessIndex;
        Push.LutSize = static_cast<f32>(LookTextures.UploadedLutSize);
    }
}

void SetScreenEffects(ToneMapPushConstants& Push, const RenderScreenEffectSettings& Effects) {
    Push.VignetteStrength = std::clamp(Effects.VignetteStrength, 0.0f, 1.0f);
    Push.VignetteStartFraction = std::clamp(Effects.VignetteStartFraction, 0.0f, 0.99f);
    Push.FilmGrainStrength = std::clamp(Effects.FilmGrainStrength, 0.0f, 1.0f);
}

}  // namespace

void Renderer::ImplState::AddToneMapPasses(FrameState& F) {
    const bool RunFxaa = F.PostSettings.AntiAliasing == AntiAliasingMode::Fxaa;
    const f32 SharpenStrength = F.PostSettings.Advanced.TaaMotionSharpenStrength;
    const bool RunMotionSharpen = F.PostSettings.AntiAliasing == AntiAliasingMode::Taa && !F.RawVisualizationMode;
    const f32 DitherStep = F.RawVisualizationMode ? 0.0f : 1.0f / 255.0f;
    AddFullscreenPass(
        "ToneMapPass",
        Pipelines.ToneMapPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ToneMapPushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.ExposureBufferBindless = F.RawVisualizationMode ? rhi::Device::InvalidBindlessIndex
                                                                 : Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
            Push.ToneMapOperator = static_cast<u32>(F.PostSettings.ToneMapper);
            Push.TonyLutBindless = LookTextures.TonyLut.BindlessIndex;
            Push.ToneCurveBufferBindless = FrameBuffers.ToneCurve.GetBindlessIndex(F.RingSlot);
            if (F.RunLocalExposure) {
                Push.LocalExposureGridBindless = Builder.ReadBuffer(AutoExposure.ExposureOffsetGridBuffer);
            }
            Push.BloomTextureBindless = F.BloomFrame.Result != nullptr ? Builder.ReadTexture(*F.BloomFrame.Result)
                                                                       : rhi::Device::InvalidBindlessIndex;
            Push.BloomIntensity = std::max(F.PostSettings.Bloom.IntensityScale, 0.0f);
            if (F.DiffusionFrame.Result != nullptr) {
                Push.DiffusionTextureBindless = Builder.ReadTexture(*F.DiffusionFrame.Result);
                Push.DiffusionStrength = std::clamp(F.PostSettings.Bloom.DiffusionStrength, 0.0f, 1.0f);
                Push.DiffusionGlowScale = BloomDiffusionGlowScale(
                    std::clamp(F.PostSettings.Bloom.DiffusionScatterFraction, 0.0f, 1.0f),
                    std::clamp(F.PostSettings.Bloom.MipCount, 1u, Targets.DiffusionChain.MipCount)
                );
            }
            if (F.PostSettings.ColorGrading.Enabled) {
                SetColorGrading(Push, F.PostSettings.ColorGrading, LookTextures);
                LastStats.ColorGradingApplied = true;
            }
            if (!F.RawVisualizationMode) {
                SetScreenEffects(Push, F.PostSettings.ScreenEffects);
                Push.FrameIndex = static_cast<u32>(TemporalFrame());
            }
            Builder.WriteOverColor(Targets.ToneMappedColor);
            return Push;
        }
    );

    if (RunFxaa) {
        AddFullscreenPass("FxaaPass", Pipelines.FxaaPipeline, F.ViewW, F.ViewH, [&](RenderGraph::PassBuilder& Builder) {
            FxaaPushConstants Push{};
            Push.SourceTextureBindless = Builder.ReadTexture(Targets.ToneMappedColor);
            Push.DitherStep = DitherStep;
            Push.InverseResolution = F.InverseViewSize;
            Builder.WriteOverColor(*F.ViewportColor);
            return Push;
        });
    } else {
        AddFullscreenPass(
            "DisplayOutputPass",
            Pipelines.DisplayOutputPipeline,
            F.ViewW,
            F.ViewH,
            [&](RenderGraph::PassBuilder& Builder) {
                DisplayOutputPushConstants Push{};
                Push.SourceTextureBindless = Builder.ReadTexture(Targets.ToneMappedColor);
                Push.VelocityBindless = Builder.ReadTexture(Targets.Velocity);
                Push.InverseResolution = F.InverseViewSize;
                Push.Sharpness = RunMotionSharpen ? std::clamp(SharpenStrength, 0.0f, 1.0f) : 0.0f;
                Push.DitherStep = DitherStep;
                Builder.WriteOverColor(*F.ViewportColor);
                return Push;
            }
        );
    }
}

}  // namespace plana::render
