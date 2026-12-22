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

void Renderer::ImplState::AddTaaAndDofPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostConfig = F.PostConfig;
    bool& RawVisualizationMode = F.RawVisualizationMode;

    AaMode = ActiveScene.PostProcess.AntiAliasing;

    if (AaMode == AntiAliasingMode::Taa) {
        const u32 CurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
        const u32 PreviousIndex = 1u - CurrentIndex;
        const bool ResetHistory = !Targets.TaaHistoryValid;

        Graph.AddPass(
            "TaaResolvePass",
            [&](RenderGraph::PassBuilder& Builder) {
                TaaPushConstants Push{};
                Push.CurrentHdrBindless = Builder.ReadTexture(*F.ResolvedHdr);
                Push.PreviousHistoryBindless = Builder.ReadTexture(Targets.TaaHistory[PreviousIndex]);
                Push.VelocityBindless = Builder.ReadTexture(Targets.Velocity);
                Push.ResetHistory = ResetHistory ? 1u : 0u;
                Push.InverseResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                Push.BlendFactor = ActiveScene.PostProcess.Advanced.TaaCurrentWeight;
                Push.MotionCurrentWeight = ActiveScene.PostProcess.Advanced.TaaMotionCurrentWeight;
                Push.HistoryClampScale = ActiveScene.PostProcess.Advanced.TaaHistoryClampScale;
                Push.ReactiveBindless = F.ParticleReactive != nullptr ? Builder.ReadTexture(*F.ParticleReactive)
                                                                      : rhi::Device::InvalidBindlessIndex;
                Push.ReactiveCurrentWeight = ActiveScene.PostProcess.TaaReactiveCurrentWeight;
                Builder.WriteColor(Targets.TaaHistory[CurrentIndex], false);
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const TaaPushConstants& Push) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.TaaPipeline);
                PassCommand.PushConstants(Pipelines.TaaPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );

        Targets.TaaHistoryValid = true;
        F.ResolvedHdr = &Targets.TaaHistory[CurrentIndex];
    } else {
        Targets.TaaHistoryValid = false;
    }

    PostConfig = ActiveScene.PostProcess;
    RawVisualizationMode = IsRawVisualizationMode(PostConfig.VisualizationMode);
    if (RawVisualizationMode) {
        PostConfig.DepthOfField.Enabled = false;
        PostConfig.MotionBlur.Enabled = false;
        PostConfig.Bloom.Enabled = false;
        PostConfig.ColorGrading.Enabled = false;
        PostConfig.ToneMapper = ToneMapOperator::Neutral;
    }

    const RenderDepthOfFieldSettings& DofConfig = PostConfig.DepthOfField;
    if (DofConfig.Enabled && !Camera.Orthographic) {
        LastStats.DepthOfFieldRendered = true;

        const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
        const f32 SensorHeightM = std::max(DofConfig.SensorHeightMm, 1.0f) * 0.001f;
        const f32 FocalLengthM = (SensorHeightM * 0.5f) / std::max(std::tan(Camera.FovYRadians * 0.5f), 1e-3f);
        const f32 FocusDistanceM = std::max(DofConfig.FocusDistanceM, FocalLengthM + 0.01f);
        const f32 ApertureDiameterM = FocalLengthM / std::max(DofConfig.ApertureFStop, 0.1f);
        Graph.AddPass(
            "BokehDepthOfFieldPass",
            [&](RenderGraph::PassBuilder& Builder) {
                DofPushConstants Push{};
                Push.InverseResolution = core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / ViewHf};
                Push.NearPlane = Camera.NearPlane;
                Push.FarPlane = Camera.FarPlane;
                Push.FocusDistance = FocusDistanceM;
                Push.CocPixelScale =
                    (ApertureDiameterM * FocalLengthM / (FocusDistanceM - FocalLengthM)) / SensorHeightM * ViewHf;
                Push.MaxCocRadiusPixels = std::clamp(
                    DofConfig.MaxCocRadiusPixels * ViewHf / std::max(1.0f, DofConfig.ReferenceHeightPixels),
                    1.0f,
                    32.0f
                );
                Push.RadiusStepScale = std::max(1.0f, Push.MaxCocRadiusPixels / 12.0f);
                Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
                Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
                Builder.WriteColor(Targets.DofColor, false);
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const DofPushConstants& Push) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.DofPipeline);
                PassCommand.PushConstants(Pipelines.DofPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        F.ResolvedHdr = &Targets.DofColor;
    }
}

void Renderer::ImplState::AddMotionBlurPass(FrameState& F) {
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const RenderMotionBlurSettings& BlurConfig = F.PostConfig.MotionBlur;
    if (!BlurConfig.Enabled || BlurConfig.ShutterFraction <= 0.0f) {
        return;
    }

    LastStats.MotionBlurRendered = true;

    Graph.AddPass(
        "MotionBlurPass",
        [&](RenderGraph::PassBuilder& Builder) {
            const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
            MotionBlurPushConstants Push{};
            Push.SampleCount = std::clamp(BlurConfig.SampleCount, 2u, 32u);
            Push.Resolution = core::Vec2{static_cast<f32>(std::max(1u, ViewW)), ViewHf};
            Push.InverseResolution = core::Vec2{1.0f / Push.Resolution.x, 1.0f / ViewHf};
            Push.NearPlane = F.Camera.NearPlane;
            Push.FarPlane = F.Camera.FarPlane;
            Push.Orthographic = F.Camera.Orthographic ? 1u : 0u;
            Push.ShutterFraction = BlurConfig.ShutterFraction;
            Push.MaxRadiusPixels = std::clamp(
                BlurConfig.MaxRadiusPixels * ViewHf / std::max(1.0f, BlurConfig.ReferenceHeightPixels),
                1.0f,
                64.0f
            );
            Push.FrameIndex = static_cast<u32>(TemporalFrame() % 1024ULL);
            Push.SoftDepthExtentM = std::max(F.PostConfig.Advanced.MotionBlurDepthExtentM, 0.001f);
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.VelocityBindless = Builder.ReadTexture(Targets.Velocity);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            Builder.WriteColor(Targets.MotionBlurColor, false);
            return Push;
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand, const MotionBlurPushConstants& Push) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.MotionBlurPipeline);
            PassCommand.PushConstants(Pipelines.MotionBlurPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    F.ResolvedHdr = &Targets.MotionBlurColor;
}

void Renderer::ImplState::AddLocalExposurePasses(FrameState& F) {
    const RenderAdvancedSettings& Advanced = F.PostConfig.Advanced;
    const bool KeepsContrast =
        Advanced.LocalExposureHighlightContrastScale >= 1.0f && Advanced.LocalExposureShadowContrastScale >= 1.0f;
    if (F.RawVisualizationMode || !F.PostConfig.AutoExposureEnabled || KeepsContrast) {
        return;
    }

    const RenderGraphBufferHandle RenderGraphLuminanceGrid =
        Graph.ImportBuffer("LuminanceGrid", AutoExposure.LuminanceGridBuffer, rhi::ResourceState::Undefined);
    F.RenderGraphExposureOffsets =
        Graph.ImportBuffer("ExposureOffsetGrid", AutoExposure.ExposureOffsetGridBuffer, rhi::ResourceState::Undefined);

    const LocalExposurePushConstants Shared{
        .ExposureBufferBindless = AutoExposure.ExposureBindless,
        .LuminanceGridBindless = AutoExposure.LuminanceGridBindless,
        .OffsetGridBindless = AutoExposure.ExposureOffsetGridBindless,
        .HighlightContrastScale = Advanced.LocalExposureHighlightContrastScale,
        .ShadowContrastScale = Advanced.LocalExposureShadowContrastScale,
        .SurroundingsFraction = Advanced.LocalExposureSurroundingsFraction,
        .MinExposureEv =
            std::min(F.PostConfig.AutoExposureMinCompensationEv, F.PostConfig.AutoExposureMaxCompensationEv),
        .MaxExposureEv = F.PostConfig.AutoExposureMaxCompensationEv,
    };
    Graph.AddPass(
        "LocalExposureBuildPass",
        [&](RenderGraph::PassBuilder& Builder) {
            LocalExposurePushConstants Push = Shared;
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Builder.ReadBuffer(F.RenderGraphExposure, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RenderGraphLuminanceGrid, rhi::ResourceState::StorageReadWrite);
            return Push;
        },
        [this](rhi::CommandList& PassCommand, const LocalExposurePushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.LocalExposureBuildPipeline);
            PassCommand.PushComputeConstants(Pipelines.LocalExposureBuildPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(LocalExposureGridSize[0], LocalExposureGridSize[1], 1u);
        }
    );
    Graph.AddPass(
        "LocalExposureResolvePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RenderGraphLuminanceGrid, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphExposure, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphExposureOffsets, rhi::ResourceState::StorageReadWrite);
        },
        [this, Shared](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.LocalExposureResolvePipeline);
            PassCommand.PushComputeConstants(Pipelines.LocalExposureResolvePipeline, &Shared, sizeof(Shared), 0);
            PassCommand.Dispatch(
                (LocalExposureGridSize[0] + 7u) / 8u,
                (LocalExposureGridSize[1] + 7u) / 8u,
                LocalExposureGridSize[2]
            );
        }
    );
}

void Renderer::ImplState::AddExposureAndBloomPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphBufferHandle& RenderGraphHistogram = F.RenderGraphHistogram;
    RenderGraphBufferHandle& RenderGraphExposure = F.RenderGraphExposure;
    RenderPostProcessSettings& PostConfig = F.PostConfig;

    const bool ForceInstant = !AutoExposure.ExposureInitialized || PostConfig.ForceInstantExposure;
    const f32 FrameDeltaSec = std::clamp(ActiveScene.DeltaSec, 1.0f / 240.0f, 0.25f);
    FrameBuffers.ToneCurveRing.Upload(RhiDevice, F.RingSlot, &PostConfig.ToneCurve, sizeof(PostConfig.ToneCurve));
    const u32 ToneCurveBindless = FrameBuffers.ToneCurveRing.Bindless[F.RingSlot];

    Graph.AddPass(
        "LuminanceHistogramPass",
        [&](RenderGraph::PassBuilder& Builder) {
            ExposurePushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.HistogramBufferBindless = AutoExposure.HistogramBindless;
            Push.ExposureBufferBindless = AutoExposure.ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            Builder.WriteBuffer(RenderGraphHistogram, rhi::ResourceState::StorageReadWrite);
            return Push;
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ExposurePushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.HistogramBuildPipeline);
            PassCommand.PushComputeConstants(Pipelines.HistogramBuildPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((ViewW + 15u) / 16u, (ViewH + 15u) / 16u, 1u);
        }
    );

    Graph.AddPass(
        "ExposureAdaptationPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RenderGraphHistogram, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RenderGraphExposure, rhi::ResourceState::StorageReadWrite);
        },
        [this, ViewW, ViewH, PostConfig, FrameDeltaSec, ForceInstant, ToneCurveBindless](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.BindComputePipeline(Pipelines.ExposureAdaptPipeline);
            ExposurePushConstants Push{};
            Push.HistogramBufferBindless = AutoExposure.HistogramBindless;
            Push.ExposureBufferBindless = AutoExposure.ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            Push.DeltaSec = FrameDeltaSec;
            Push.AdaptationSpeed = PostConfig.AdaptationSpeed;
            Push.TargetExposureScale = std::exp2(PostConfig.ExposureCompensationEv);
            Push.AutoExposureEnabled = PostConfig.AutoExposureEnabled ? 1u : 0u;
            Push.ManualExposureLinear = std::exp2(PostConfig.ExposureCompensationEv);
            Push.MinExposureScale =
                std::exp2(std::min(PostConfig.AutoExposureMinCompensationEv, PostConfig.AutoExposureMaxCompensationEv));
            Push.MaxExposureScale = std::exp2(PostConfig.AutoExposureMaxCompensationEv);
            Push.ForceInstantAdapt = ForceInstant ? 1u : 0u;
            Push.MinMeteredLuminance = PostConfig.Advanced.ExposureMinMeteredRatio;
            Push.MaxMeteredLuminance = std::max(PostConfig.Advanced.ExposureMaxMeteredRatio, Push.MinMeteredLuminance);
            Push.MeteredLowFraction = PostConfig.Advanced.ExposureMeteredLowFraction;
            Push.MeteredHighFraction = PostConfig.Advanced.ExposureMeteredHighFraction;
            Push.CompensatedFraction = PostConfig.Advanced.ExposureCompensatedFraction;
            Push.ToneMapOperator = static_cast<u32>(PostConfig.ToneMapper);
            Push.ToneCurveBufferBindless = ToneCurveBindless;
            Push.TonyLutBindless = LookTextures.TonyLutBindless;
            PassCommand.PushComputeConstants(Pipelines.ExposureAdaptPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, 1u, 1u);
        }
    );
    AutoExposure.ExposureInitialized = true;
    AddLocalExposurePasses(F);

    const RenderBloomSettings& BloomConfig = PostConfig.Bloom;
    if (!BloomConfig.Enabled) {
        return;
    }
    if (BloomConfig.IntensityScale > 0.0f && Targets.BloomChain.MipCount > 0u) {
        AddBloomChainPasses(
            F,
            Targets.BloomChain,
            F.BloomFrame,
            BloomChainRun{
                .PassPrefix = "Bloom",
                .Threshold = std::max(BloomConfig.ThresholdRatio, 0.0f),
                .SoftKnee = BloomConfig.SoftKneeRatio,
                .Scatter = BloomConfig.ScatterFraction,
                .MipCount = BloomConfig.MipCount,
            }
        );
        LastStats.BloomMipsRendered = F.BloomFrame.LevelsUsed;
    }

    if (BloomConfig.DiffusionStrength > 0.0f) {
        if (Targets.DiffusionChain.MipCount == 0u) {
            CreateBloomChain(Targets.DiffusionChain, "BloomDiffusion", ViewW, ViewH);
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
                    .Scatter = BloomConfig.DiffusionScatterFraction,
                    .MipCount = BloomConfig.MipCount,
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
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const RenderGraphBufferHandle RenderGraphExposure = F.RenderGraphExposure;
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
        Graph.AddPass(
            PassName,
            [&](RenderGraph::PassBuilder& Builder) {
                BloomPushConstants Push = Settings;
                Push.SourceTextureBindless = Builder.ReadTexture(Source);
                if (AddSource != nullptr) {
                    Push.AddTextureBindless = Builder.ReadTexture(*AddSource);
                }
                if (Push.Mode == 0u) {
                    Builder.ReadBuffer(RenderGraphExposure, rhi::ResourceState::ShaderRead);
                }
                Builder.WriteColor(Target, false);
                return Push;
            },
            [this, TargetW, TargetH](rhi::CommandList& PassCommand, const BloomPushConstants& Push) {
                PassCommand.SetViewportAndScissor(TargetW, TargetH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.BloomPipeline);
                PassCommand.PushConstants(Pipelines.BloomPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    };

    BloomPushConstants Prefilter{};
    Prefilter.ExposureBufferBindless = AutoExposure.ExposureBindless;
    Prefilter.Mode = 0u;
    Prefilter.SourceTexelSize = core::Vec2{
        1.0f / static_cast<f32>(std::max(1u, ViewW)),
        1.0f / static_cast<f32>(std::max(1u, ViewH)),
    };
    Prefilter.Threshold = Run.Threshold;
    Prefilter.SoftKnee = Run.SoftKnee;
    AddChainPass(Prefix + "PrefilterPass", *F.ResolvedHdr, nullptr, Chain.Down[0], 0u, Prefilter);

    for (u32 Level = 1; Level < Frame.LevelsUsed; ++Level) {
        BloomPushConstants Down{};
        Down.Mode = 1u;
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
        Up.Mode = 2u;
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

void Renderer::ImplState::AddToneMapPasses(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RenderGraphBufferHandle& RenderGraphExposure = F.RenderGraphExposure;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostConfig = F.PostConfig;
    bool& RawVisualizationMode = F.RawVisualizationMode;
    const BloomChainFrame& BloomFrame = F.BloomFrame;
    const BloomChainFrame& DiffusionFrame = F.DiffusionFrame;
    const bool HasLocalExposure = F.RenderGraphExposureOffsets.IsValid();

    const bool RunFxaa = (AaMode == AntiAliasingMode::Fxaa);
    GraphTexture& ToneMapped = RunFxaa ? Targets.LdrPostTemporary : *F.ViewportColor;
    const bool FinalPassNeedsSideEffect = !RunFxaa && !HasSelectionOutline && !HasDebugLines && !HasOverlay &&
        !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain();

    const u32 ToneCurveBindless = FrameBuffers.ToneCurveRing.Bindless[F.RingSlot];

    Graph.AddPass(
        "ToneMapPass",
        [&](RenderGraph::PassBuilder& Builder) {
            ToneMapPushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(*F.ResolvedHdr);
            Push.ExposureBufferBindless =
                RawVisualizationMode ? rhi::Device::InvalidBindlessIndex : AutoExposure.ExposureBindless;
            Push.ToneMapOperator = static_cast<u32>(PostConfig.ToneMapper);
            Push.TonyLutBindless = LookTextures.TonyLutBindless;
            Push.ToneCurveBufferBindless = ToneCurveBindless;
            if (HasLocalExposure) {
                Push.LocalExposureGridBindless = AutoExposure.ExposureOffsetGridBindless;
            }
            Push.BloomTextureBindless = BloomFrame.Result != nullptr ? Builder.ReadTexture(*BloomFrame.Result)
                                                                     : rhi::Device::InvalidBindlessIndex;
            Push.BloomIntensity = std::max(PostConfig.Bloom.IntensityScale, 0.0f);
            if (DiffusionFrame.Result != nullptr) {
                Push.DiffusionTextureBindless = Builder.ReadTexture(*DiffusionFrame.Result);
                Push.DiffusionStrength = std::clamp(PostConfig.Bloom.DiffusionStrength, 0.0f, 1.0f);
                Push.DiffusionGlowScale = BloomDiffusionGlowScale(
                    std::clamp(PostConfig.Bloom.DiffusionScatterFraction, 0.0f, 1.0f),
                    std::clamp(PostConfig.Bloom.MipCount, 1u, Targets.DiffusionChain.MipCount)
                );
            }
            const RenderColorGradingSettings& Grading = PostConfig.ColorGrading;
            if (Grading.Enabled) {
                Push.ColorGradingEnabled = 1u;
                Push.ShadowTintAndPivot = core::Vec4{Grading.ShadowTint, Grading.ShadowMidPivot};
                Push.MidtoneTintAndPivot = core::Vec4{Grading.MidtoneTint, Grading.MidHighlightPivot};
                Push.HighlightTintAndSaturation = core::Vec4{Grading.HighlightTint, Grading.Saturation};
                Push.Contrast = Grading.Contrast;
                Push.LutStrength = Grading.LutStrength;
                if (LookTextures.UploadedLutSize >= 2u &&
                    LookTextures.ColorLutBindless != rhi::Device::InvalidBindlessIndex) {
                    Push.LutTextureBindless = LookTextures.ColorLutBindless;
                    Push.LutSize = static_cast<f32>(LookTextures.UploadedLutSize);
                }
                LastStats.ColorGradingApplied = true;
            }
            if (!RawVisualizationMode) {
                const RenderScreenEffectSettings& Effects = PostConfig.ScreenEffects;
                Push.VignetteStrength = std::clamp(Effects.VignetteStrength, 0.0f, 1.0f);
                Push.VignetteStartFraction = std::clamp(Effects.VignetteStartFraction, 0.0f, 0.99f);
                Push.FilmGrainStrength = std::clamp(Effects.FilmGrainStrength, 0.0f, 1.0f);
                Push.FrameIndex = static_cast<u32>(TemporalFrame());
            }
            Builder.ReadBuffer(RenderGraphExposure, rhi::ResourceState::ShaderRead);
            if (HasLocalExposure) {
                Builder.ReadBuffer(F.RenderGraphExposureOffsets, rhi::ResourceState::ShaderRead);
            }
            Builder.WriteColor(ToneMapped, false);
            if (FinalPassNeedsSideEffect) {
                Builder.MarkSideEffect();
            }
            return Push;
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ToneMapPushConstants& Push) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ToneMapPipeline);
            PassCommand.PushConstants(Pipelines.ToneMapPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );

    if (RunFxaa) {
        Graph.AddPass(
            "FxaaPass",
            [&](RenderGraph::PassBuilder& Builder) {
                FxaaPushConstants Push{};
                Push.SourceTextureBindless = Builder.ReadTexture(Targets.LdrPostTemporary);
                Push.Enabled = 1u;
                Push.InverseResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                Builder.WriteColor(*F.ViewportColor, false);
                if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture &&
                    !RhiDevice.HasSwapchain()) {
                    Builder.MarkSideEffect();
                }
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const FxaaPushConstants& Push) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.FxaaPipeline);
                PassCommand.PushConstants(Pipelines.FxaaPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }

    CameraHistory.PreviousCameraOrigin = Camera.WorldOrigin;
    CameraHistory.PreviousUnjitteredViewProj = UnjitteredViewProj;
    CameraHistory.HasPreviousCamera = true;
}

}  // namespace plana::render
