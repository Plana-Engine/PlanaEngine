#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] core::Vec3 WrapToWorldPatternPeriod(const core::WorldPosition64& Position) noexcept {
    constexpr auto Period = static_cast<f64>(interop::WorldPatternPeriodM);
    const auto Wrap = [](f64 Value) {
        return static_cast<f32>(Value - (std::round(Value / Period) * Period));
    };
    return core::Vec3{Wrap(Position.X), Wrap(Position.Y), Wrap(Position.Z)};
}

bool DrawsBefore(const ExplicitDraw& Left, const ExplicitDraw& Right) {
    const f32 LeftDistance = std::isfinite(Left.CameraDistanceSquared) ? Left.CameraDistanceSquared : 0.0f;
    const f32 RightDistance = std::isfinite(Right.CameraDistanceSquared) ? Right.CameraDistanceSquared : 0.0f;
    return LeftDistance != RightDistance ? LeftDistance > RightDistance : Left.TieKey < Right.TieKey;
}

}  // namespace

bool Renderer::ImplState::PreparePbrFrame(FrameState& F) {
    PLANA_PROFILE_SCOPE("Renderer::PreparePbrFrame");
    AssetCache.BeginFrameUploads();
    AssetCache.SetMaterialSampler(EnsureMaterialSampler(ActiveScene.PostProcess.TextureMaxAnisotropy));
    AssetCache.SetMaterialOverrides(ActiveScene.MaterialOverrides);

    if (!EnsureShadowMapArray(ActiveScene.Environment.ShadowMapResolution) || !PlaceLocalLights(F.Camera)) {
        return false;
    }
    F.SurfacePipelines = &SelectSurfacePipelines();
    RefreshSkyLight(F.SafeSun);
    UpdateToonRampAtlas(F.ToonConfig);
    EnsureToonMatCap();
    UpdateColorLut(ActiveScene.PostProcess.ColorGrading);
    if (ActiveScene.PostProcess.ToneMapper == ToneMapOperator::TonyMcMapface) {
        EnsureTonyLut();
    }

    F.RaysHitCharacters = WantsRaysToHitCharacters();
    F.CpuInstances.reserve(ActiveScene.Objects.size() * 2u + 1u);
    for (usize ObjectIndex = 0; ObjectIndex < ActiveScene.Objects.size(); ++ObjectIndex) {
        AppendObjectInstances(F, ObjectIndex);
    }
    AppendParticleMeshInstances(F);
    std::ranges::sort(F.TransparentDraws, DrawsBefore);
    std::ranges::sort(F.SeeThroughDraws, DrawsBefore);
    F.PbrInstanceCount = static_cast<u32>(F.CpuInstances.size());

    ChooseDepthPasses(F);
    const u32 CasterMapResolution = F.ToonInstanceCount > 0u ? Shadows.ShadowMapResolution : 0u;
    for (CasterMap& Map : Shadows.CascadeCasterMaps) {
        if (!EnsureCasterMap(Map, CasterMapResolution)) {
            return false;
        }
    }
    if (!PlaceDeformedVertices(F)) {
        return false;
    }
    AssetCache.SyncMaterialBuffer();
    return EnsureInstanceAndIndirectCapacity(F.PbrInstanceCount);
}

bool Renderer::ImplState::WantsScreenReflections() const {
    const RenderPostProcessSettings& Post = ActiveScene.PostProcess;
    return Post.ScreenReflections.Quality != ScreenReflectionQuality::Off &&
        Post.ScreenReflections.MaxRoughness > 0.0f && Post.AntiAliasing == AntiAliasingMode::Taa;
}

void Renderer::ImplState::ChooseDepthPasses(FrameState& F) const {
    const RenderPostProcessSettings& Post = ActiveScene.PostProcess;
    const ToonShadingParams& Toon = F.ToonConfig.Shading;
    const bool HasInstances = F.PbrInstanceCount > 0u;
    const bool HasToonHair = F.HairStencilInstanceCount > 0u;

    F.RunSeeThrough = Toon.EyesThroughHair.Enabled && HasToonHair && !F.SeeThroughDraws.empty();
    F.RunFaceDepth = F.RunSeeThrough && !F.FaceDepthDraws.empty();
    F.RunLidDepth = Toon.Eyes.LayersBlend > 0.0f && !F.LidDepthDraws.empty();
    F.RunHairDepth = HasToonHair && (Toon.BangsShadow.Enabled || F.RunSeeThrough);
    F.RunScreenOcclusion =
        HasInstances && (Post.AmbientOcclusion.Enabled || ActiveScene.Environment.ContactShadowLengthM > 0.0f);
    F.RunScreenReflections = HasInstances && WantsScreenReflections();
    F.RunSunVisibility = HasInstances && WantsTracedShadows() && ActiveScene.Environment.SunIntensity > 0.0f;
    F.RunPanelVisibility = HasInstances && WantsTracedPanelShadows();
    F.RunGiLookup = HasInstances && WantsProbeGi() && RhiDevice.GetProperties().SupportsRayQuery;
    F.RunOcclusionCulling = HasInstances && Post.GpuCullingEnabled && Post.OcclusionCullingEnabled;

    F.RunSceneBehindCopy = std::ranges::any_of(F.TransparentDraws, [](const ExplicitDraw& Draw) {
        return !Draw.CustomShaderPath.empty();
    });
}

bool Renderer::ImplState::UploadInstances(const FrameState& F) {
    if (!F.CpuInstances.empty() &&
        !FrameBuffers.InstanceBuffers[F.RingSlot]
             .Upload(RhiDevice, F.CpuInstances.data(), F.CpuInstances.size() * sizeof(GpuInstanceData))) {
        PLANA_LOG_ERROR("The {} instances of this frame could not be uploaded", F.CpuInstances.size());
        return false;
    }
    return FrameBuffers.ActiveMorphs.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(F.CpuActiveMorphs))) &&
        UploadBonePalettes(F);
}

bool Renderer::ImplState::UploadBonePalettes(const FrameState& F) {
    const usize SizeBytes = F.BoneMatrixCount * sizeof(core::Mat4);
    auto* const Matrices =
        static_cast<core::Mat4*>(FrameBuffers.BonePalette.BeginWrites(RhiDevice, F.RingSlot, SizeBytes));
    if (Matrices == nullptr) {
        return false;
    }
    for (const DrawnBonePalette& Palette : F.BonePalettes) {
        std::ranges::copy(Palette.Current, Matrices + Palette.Offset);
        std::ranges::copy(Palette.Previous, Matrices + Palette.PreviousOffset());
    }
    FrameBuffers.BonePalette.FinishWrites(RhiDevice, F.RingSlot);
    return true;
}

core::Mat4 Renderer::ImplState::MakeJitteredViewProj(FrameState& F) const {
    if (ActiveScene.PostProcess.AntiAliasing != AntiAliasingMode::Taa) {
        return F.UnjitteredViewProj;
    }
    const u32 SampleIndex = static_cast<u32>((TemporalFrame() % 8ULL) + 1ULL);
    F.ScreenJitterNdc =
        (0.5f - core::Vec2{HaltonSequence(SampleIndex, 2u), HaltonSequence(SampleIndex, 3u)}) * 2.0f / F.ViewSize;
    return ShiftProjection(F.Camera.ComputeProjection(), F.ScreenJitterNdc) * F.Camera.ComputeCameraRelativeView();
}

void Renderer::ImplState::FillCameraGlobals(FrameState& F, GpuSceneGlobals& Globals) const {
    const CameraData& Camera = F.Camera;
    Globals.CameraRelativeViewProj = MakeJitteredViewProj(F);
    Globals.UnjitteredViewProj = F.UnjitteredViewProj;
    Globals.PreviousUnjitteredViewProj =
        CameraHistory.HasPreviousCamera ? CameraHistory.PreviousUnjitteredViewProj : F.UnjitteredViewProj;
    Globals.InverseViewProj = glm::inverse(F.UnjitteredViewProj);
    Globals.CameraRelativeView = Camera.ComputeCameraRelativeView();
    Globals.ViewportSizeAndInverse = core::Vec4{F.ViewSize, F.InverseViewSize};
    Globals.CameraParams = core::Vec4{
        Camera.NearPlane,
        Camera.FarPlane,
        std::tan(Camera.FovYRadians * 0.5f),
        Camera.AspectRatio,
    };
    // Temporal anti-aliasing averages many jittered samples of a pixel, so it can take them from a mip a level finer.
    Globals.MaterialMipBias = ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa ? -1.0f : 0.0f;
    Globals.CameraOrthographic = Camera.Orthographic ? 1u : 0u;
    Globals.CameraOrthographicHalfHeight = Camera.Orthographic ? 0.5f * Camera.OrthographicHeight : 0.0f;
    Globals.PatternOriginAndTime = core::Vec4{WrapToWorldPatternPeriod(Camera.WorldOrigin), ActiveScene.ElapsedSec};
    Globals.ExposureBufferBindless = AutoExposure.ExposureStateBuffer.GetIndexForGpuTable();
}

void Renderer::ImplState::FillEnvironmentGlobals(const FrameState& F, GpuSceneGlobals& Globals) const {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    Globals.SunDirectionAndIntensity = core::Vec4{F.SafeSun, Environment.SunIntensity};
    Globals.SunColorAndIblIntensity = core::Vec4{Environment.SunColor, Environment.IblIntensity};
    Globals.SkyHorizonColor = core::Vec4{Environment.SkyHorizonColor, 1.0f};
    Globals.SkyZenithColor = core::Vec4{Environment.SkyZenithColor, 1.0f};
    Globals.GroundAlbedoColor = core::Vec4{Environment.GroundColor, 1.0f};
    const SkyCubes& Sky = Ibl.Cubes[Ibl.ShownCubes];
    Globals.SkyCubeBindless = Sky.Sky.BindlessIndex;
    Globals.IrradianceCubeBindless = Sky.Irradiance.BindlessIndex;
    Globals.PrefilteredCubeBindless = Sky.Prefiltered.BindlessIndex;
    Globals.BrdfLutBindless = Ibl.BrdfLut.BindlessIndex;
    if (Ibl.TablesRadiusKm) {
        Globals.SkyTableBindless = Ibl.SkyTable.BindlessIndex;
        Globals.CameraRadiusKm = *Ibl.TablesRadiusKm;
        Globals.SunColorAndIblIntensity.w /= SkyTableLight;
        if (IsAirVisible(F.Camera)) {
            Globals.AirTableBindless = Ibl.AirTable.BindlessIndex;
        }
    }

    Globals.CascadeViewProj = F.CascadeMatrices;
    Globals.CascadeEndDistances = F.CascadeSplits;
    Globals.CascadeCount = F.ActiveCascadeCount;
    Globals.ShadowArrayBindless = Shadows.ShadowArray.GetIndexForGpuTable();
    for (u32 Cascade = 0; Cascade < MaxShadowCascades; ++Cascade) {
        Globals.CascadeCasterMapBindless[Cascade] = Shadows.CascadeCasterMaps[Cascade].Texture.GetIndexForGpuTable();
    }
    Globals.ShadowNormalBias = Environment.ShadowNormalBiasM;
    Globals.SunShadowTexel = 1.0f / static_cast<f32>(std::max(1u, Shadows.ShadowMapResolution));
    Globals.SunShadowFilterScale = Advanced.SunShadowFilterScale;
    Globals.LocalShadowFilterScale = Advanced.LocalShadowFilterScale;
    Globals.GiSurfaceBias = Advanced.GiSurfaceBiasFraction;
    Globals.VisualizationMode = ActiveScene.PostProcess.VisualizationMode;
}

void Renderer::ImplState::FillGeometryGlobals(const FrameState& F, GpuSceneGlobals& Globals) {
    Globals.CameraExposure = ActiveScene.CameraExposure;
    Globals.VertexBufferBindless = AssetCache.GetVertexBuffer().GetIndexForGpuTable();
    Globals.IndexBufferBindless = AssetCache.GetIndexBuffer().GetIndexForGpuTable();
    Globals.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBuffer().GetIndexForGpuTable();
    Globals.MaterialBufferBindless = AssetCache.GetMaterialBuffer().GetIndexForGpuTable();
    Globals.InstanceBufferBindless = FrameBuffers.InstanceBuffers[F.RingSlot].GetIndexForGpuTable();
    Globals.DeformedVertexBufferBindless = Deform.DeformedVertexBuffer.GetIndexForGpuTable();
}

// The images that other passes of this frame render and the surface shaders read. They stay invalid when the pass
// does not run.
void Renderer::ImplState::FillScreenTextureGlobals(const FrameState& F, GpuSceneGlobals& Globals) const {
    Globals.PrepassDepthBindless = Targets.PrepassDepth.GetIndexForGpuTable();
    if (F.RunFaceDepth) {
        Globals.ToonFaceDepthBindless = Targets.ToonFaceDepth.GetIndexForGpuTable();
    }
    if (F.RunLidDepth) {
        Globals.ToonLidDepthBindless = Targets.ToonLidDepth.GetIndexForGpuTable();
    }
    if (F.RunSceneBehindCopy) {
        Globals.SceneBehindColorBindless = Targets.RefractedHdrColor.GetIndexForGpuTable();
    }
    if (F.RunHairDepth) {
        Globals.ToonHairDepthBindless = Targets.ToonHairDepth.GetIndexForGpuTable();
    }
    if (F.RunScreenOcclusion) {
        Globals.ScreenOcclusionBindless = Targets.ScreenOcclusion[1].GetIndexForGpuTable();
    }
    if (F.RunSunVisibility) {
        Globals.SunVisibilityBindless = Targets.SunVisibility.GetIndexForGpuTable();
    }
    if (F.RunGiLookup) {
        Globals.GiLookupBindless = Targets.GiLookup.GetIndexForGpuTable();
    }
    if (F.RunPanelVisibility) {
        Globals.PanelDiffuseBindless = Targets.PanelVisibility[0].GetIndexForGpuTable();
        Globals.PanelSpecularBindless = Targets.PanelVisibility[1].GetIndexForGpuTable();
    }
    if (F.RunScreenReflections) {
        Globals.ScreenReflectionBindless =
            Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)].GetIndexForGpuTable();
    }
    if (F.ReflectionDepth != nullptr) {
        Globals.ReflectionDepthBindless = F.ReflectionDepth->GetIndexForGpuTable();
    }
    if (VolumetricFog.FogActive) {
        Globals.FogParamsBindless = VolumetricFog.FogParamsRing.GetBindlessIndex(F.RingSlot);
        Globals.FogIntegratedBindless = VolumetricFog.FogIntegrated.GetIndexForGpuTable();
    }
}

void Renderer::ImplState::FillToonGlobals(const FrameState& F, GpuSceneGlobals& Globals) const {
    const ToonShadingParams& Toon = F.ToonConfig.Shading;
    const f32 PixelScale = F.ViewSize.y / std::max(1.0f, F.ToonConfig.OutlineReferenceHeightPixels);
    Globals.ToonLightParams = core::Vec4{
        Toon.Light.DirectScale,
        Toon.Light.AmbientScale,
        Toon.Light.IblFlattenBlend,
        Toon.Light.MinShadowRatio,
    };
    Globals.ToonIndirectParams = core::Vec4{
        Toon.Light.IndirectCameraPullBlend,
        Toon.Light.IndirectHeadSphericalBlend,
        Toon.Light.IndirectMaxSaturation,
        Toon.Light.IndirectSkinSaturation,
    };
    Globals.ToonIndirectRangeAndOutline = core::Vec4{
        Toon.Light.IndirectMinValueRatio,
        Toon.Light.IndirectMaxValueRatio,
        Toon.Light.FarSideShadowRatio,
        Toon.Outline.FlattenViewZBlend,
    };
    Globals.ToonLightLimitParams = core::Vec4{
        Toon.Light.MaxRatio,
        Toon.Rim.LightFacingBlend,
        Toon.Rim.FresnelExponent,
        Toon.Rim.DarkStrength,
    };
    Globals.ToonSurfaceParams = core::Vec4{
        Toon.Light.SkinWarmingRatio,
        Toon.Shine.FabricRoughnessLookBlend,
        Toon.HairShine.FineStrandStrength,
        Toon.Eyes.LayersBlend,
    };
    const auto CosSpan = [](f32 AngleDeg) {
        return std::max(1.0f - std::cos(glm::radians(std::clamp(AngleDeg, 5.0f, 90.0f))), 1e-3f);
    };
    Globals.ToonSeeThroughParams = core::Vec4{
        Toon.EyesThroughHair.MaxDepthM,
        CosSpan(Toon.EyesThroughHair.HorizontalAngleDeg),
        CosSpan(Toon.EyesThroughHair.VerticalAngleDeg),
        Toon.Light.LocalValuePreserveBlend,
    };
    Globals.ToonFabricParams = core::Vec4{
        Toon.Shine.FabricSheenStrength,
        Toon.Shine.FabricRimDarkeningStrength,
        Toon.HairShine.ShadeSphericalBlend,
        Toon.Shine.FabricFiberRatio,
    };
    Globals.ToonSssTintAndStrength = core::Vec4{Toon.SkinGlow.Tint, Toon.SkinGlow.Strength};
    Globals.ToonRimColorAndStrength = core::Vec4{Toon.Rim.Color, Toon.Rim.Strength};
    Globals.ToonRimParams = core::Vec4{
        Toon.Rim.WidthPixels * PixelScale,
        Toon.Rim.DepthThresholdM,
        Toon.Rim.ShadowSideScale,
        Toon.Rim.Enabled ? 1.0f : 0.0f,
    };
    Globals.ToonFaceParams = core::Vec4{
        Toon.Face.SdfSoftnessRatio,
        Toon.Face.SphericalNormalBlend,
        Toon.Face.NoseLineStrength,
        Toon.Eyes.AlwaysLitRatio,
    };
    Globals.ToonHairShadowParams = core::Vec4{
        Toon.BangsShadow.OffsetPixels * PixelScale,
        Toon.BangsShadow.Strength,
        Toon.BangsShadow.MaxDepthM,
        Toon.BangsShadow.Enabled ? 1.0f : 0.0f,
    };
    Globals.ToonHairSpecularParams = core::Vec4{
        Toon.HairShine.Strength,
        Toon.HairShine.Exponent,
        Toon.HairShine.ShiftRatio,
        Toon.HairShine.SphericalBlend,
    };
    Globals.ToonHairSpecularParams2 = core::Vec4{
        Toon.HairShine.SecondaryStrength,
        Toon.HairShine.SecondaryExponent,
        Toon.HairShine.SecondaryShiftRatio,
        Toon.HairShine.ViewLockBlend,
    };
    Globals.ToonEyeParams = core::Vec4{
        Toon.Eyes.ParallaxDepthUv,
        Toon.Eyes.HighlightStrength,
        Toon.Eyes.HighlightExponent,
        Toon.HairShine.StrandSplit,
    };
    Globals.ToonSpecularParams = core::Vec4{
        Toon.Shine.SpecularStrength,
        Toon.Shine.MatCapStrength,
        Toon.Shine.MatCapShadowScale,
        Toon.Rim.BlackSurfaceScale,
    };
    Globals.ToonOutlineParams = core::Vec4{
        Toon.Outline.WidthPixels * PixelScale,
        Toon.Outline.MaxWidthM,
        Toon.Outline.FadeStartM,
        Toon.Outline.FadeStartM + Toon.Outline.FadeLengthM,
    };
    Globals.ToonOutlineColorAndBias = core::Vec4{Toon.Outline.Tint, Toon.Outline.DepthBiasNdc};
    Globals.ToonRampAtlasBindless = LookTextures.ToonRampAtlas.BindlessIndex;
    Globals.ToonMatCapBindless = LookTextures.ToonMatCap.BindlessIndex;
    Globals.ToonScreenAoStrength = Toon.Light.ScreenAoStrength;
    Globals.ToonShadeSkyColorBlend = Toon.Light.ShadeSkyColorBlend;
}

bool Renderer::ImplState::UploadPbrFrameData(FrameState& F) {
    ComputeCascadedShadowMatrices(
        F.Camera,
        F.SafeSun,
        ActiveScene.Environment,
        Shadows.ShadowMapResolution,
        F.ActiveCascadeCount,
        F.CascadeSplits,
        F.CascadeMatrices
    );
    Shadows.LastCascadeSplits = F.CascadeSplits;
    // The trace reads the previous frame's image.
    F.RunScreenReflections = F.RunScreenReflections && Targets.TaaHistoryValid && CameraHistory.HasPreviousCamera &&
        EnsureScreenReflectionTargets(core::UVec2{F.ViewW, F.ViewH});
    if (F.RunScreenReflections && !F.TransparentDraws.empty()) {
        F.ReflectionDepth = &Targets.ReflectionDepth;
    }

    GpuSceneGlobals Globals{};
    FillCameraGlobals(F, Globals);
    FillEnvironmentGlobals(F, Globals);
    FillGeometryGlobals(F, Globals);
    FillToonGlobals(F, Globals);
    OrderTransparentRuns(F);
    if (!PrepareLocalLights(F.Camera, F.RingSlot, Globals) || !PrepareDecals(F.Camera, F.RingSlot, Globals) ||
        !PrepareVolumetrics(F.Camera, F.RingSlot, F.ViewW, F.ViewH) || !PrepareParticles(F.Camera, F.RingSlot) ||
        !PrepareWaterRipples(F, Globals) || !PrepareSea(F, Globals)) {
        return false;
    }
    HideIdleParticleMeshInstances(F);
    if (!UploadInstances(F)) {
        return false;
    }
    if (!PrepareRayScene(F) || !PrepareProbeGi(F, Globals)) {
        return false;
    }
    F.RunGiLookup = F.RunGiLookup && ProbeGi.Active;
    // Captures draw the scene with the globals made so far: all lighting comes before them, the textures of the main
    // view after them.
    PrepareReflectionProbes(F.Camera, F.RingSlot, F.SafeSun, Globals);
    FillScreenTextureGlobals(F, Globals);
    F.RunOcclusionCulling = F.RunOcclusionCulling && PrepareOcclusionCulling(F);
    const RenderToneCurveSettings& ToneCurve = ActiveScene.PostProcess.ToneCurve;
    return FrameBuffers.ToneCurve.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(&ToneCurve, 1u))) &&
        FrameBuffers.Globals.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(&Globals, 1u)));
}

PbrPushConstants Renderer::ImplState::ReadPbrGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    PbrPushConstants Push{};
    Push.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Builder.ReadBuffer(AssetCache.GetVertexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetIndexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
    if (F.DeformedVertexCount > 0u) {
        Builder.ReadBuffer(Deform.DeformedVertexBuffer);
    }
    Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
    for (CasterMap& Map : Shadows.CascadeCasterMaps) {
        if (Map.Texture.IsValid()) {
            Builder.ReadTexture(Map.Texture);
        }
    }
    if (Shadows.LocalCasterMap.Texture.IsValid()) {
        Builder.ReadTexture(Shadows.LocalCasterMap.Texture);
    }
    ReadProbeGi(Builder);
    if (Ripples.LifeLeftSec > 0.0f) {
        Builder.ReadTexture(Ripples.Heights[Ripples.Newest]);
    }
    return Push;
}

ShadowPushConstants Renderer::ImplState::ReadShadowGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(AssetCache.GetVertexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetIndexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    ShadowPushConstants Push{};
    Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Push.MaterialBufferBindless = Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    Push.ExtraVertexBufferBindless = Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
    return Push;
}

void Renderer::ImplState::ReadRayHitGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Builder.ReadBuffer(AssetCache.GetVertexBuffer());
    Builder.ReadBuffer(AssetCache.GetIndexBuffer());
    Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
    ReadProbeGi(Builder);
}

void Renderer::ImplState::ReadIndirectDraws(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(FrameBuffers.IndirectBuffers[F.RingSlot], rhi::ResourceState::IndirectArgument);
    Builder.ReadBuffer(FrameBuffers.DrawCountBuffers[F.RingSlot], rhi::ResourceState::IndirectArgument);
}

void Renderer::ImplState::ReadProbeGi(RenderGraph::PassBuilder& Builder) {
    if (ProbeGi.Active) {
        Builder.ReadTexture(ProbeGi.IrradianceAtlas.Texture);
        Builder.ReadTexture(ProbeGi.DistanceAtlas.Texture);
        Builder.ReadBuffer(ProbeGi.ProbeStates);
    }
}

}  // namespace plana::render
