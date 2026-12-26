#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] core::Vec4 GiRayRotation(u64 FrameIndex) {
    const auto Index = static_cast<u32>((FrameIndex % 4096ULL) + 1ULL);
    const f32 U1 = HaltonSequence(Index, 2u);
    const f32 U2 = HaltonSequence(Index, 3u);
    const f32 U3 = HaltonSequence(Index, 5u);
    const f32 TwoPi = 6.28318530718f;
    const f32 A = std::sqrt(1.0f - U1);
    const f32 B = std::sqrt(U1);
    return core::Vec4{
        A * std::sin(TwoPi * U2),
        A * std::cos(TwoPi * U2),
        B * std::sin(TwoPi * U3),
        B * std::cos(TwoPi * U3)
    };
}

[[nodiscard]] GiVolumeKey MakeGiVolumeKey(const RenderGiVolume& Volume) {
    return GiVolumeKey{
        .EntityId = Volume.EntityId,
        .WorldPosition = {Volume.WorldPosition.X, Volume.WorldPosition.Y, Volume.WorldPosition.Z},
        .HalfExtentsM = Volume.HalfExtentsM,
        .ProbeSpacingM = Volume.ProbeSpacingM,
    };
}

// Without what only the view, the motion or a character's pose changes.
[[nodiscard]] RenderObject AsProbesSee(RenderObject Object) {
    const RenderObject Default{};
    Object.PreviousWorldPosition = Default.PreviousWorldPosition;
    Object.PreviousRotation = Default.PreviousRotation;
    Object.PreviousScale = Default.PreviousScale;
    Object.HasPreviousTransform = Default.HasPreviousTransform;
    Object.WaitForAssetLoad = Default.WaitForAssetLoad;
    Object.BonePaletteOffset = Default.BonePaletteOffset;
    Object.PreviousBonePaletteOffset = Default.PreviousBonePaletteOffset;
    Object.MorphChannelOffset = Default.MorphChannelOffset;
    Object.FaceCenterWorld = Default.FaceCenterWorld;
    Object.FaceForward = Default.FaceForward;
    Object.FaceRight = Default.FaceRight;
    return Object;
}

}  // namespace

bool Renderer::ImplState::EnsureProbeGiAtlas(
    ProbeGiAtlas& Atlas,
    u32 Rows,
    u32 TexelsPerProbe,
    rhi::Format PixelFormat,
    const char* Name
) {
    if (Atlas.Texture.IsValid() && Atlas.Rows == Rows) {
        return true;
    }
    const u32 TileSize = TexelsPerProbe + 2u;
    Atlas.Rows = Rows;
    return Atlas.Texture.Create(
        RhiDevice,
        rhi::TextureDescription{
            .Width = interop::GiAtlasProbesPerRow * TileSize,
            .Height = Rows * TileSize,
            .PixelFormat = PixelFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = Name,
        },
        LinearClampSampler
    );
}

bool Renderer::ImplState::WantsProbeGi() const {
    return ActiveScene.PostProcess.Gi.Enabled && !ActiveScene.GiVolumes.empty();
}

ProbeGiLightInputs Renderer::ImplState::GatherProbeGiLightInputs() const {
    ProbeGiLightInputs Inputs{
        .DirectionToSun = ActiveScene.DirectionToSun,
        .CameraExposure = ActiveScene.CameraExposure,
        .CameraExposureEv100 = ActiveScene.PostProcess.CameraExposureEv100,
        .Environment = ActiveScene.Environment,
        .LightningIlluminance = ActiveScene.Weather.LightningIlluminance,
        .LightningDirection = ActiveScene.Weather.LightningDirection,
        .Gi = ActiveScene.PostProcess.Gi,
        .Advanced = ActiveScene.PostProcess.Advanced,
        .Objects = {},
        .LocalLights = ActiveScene.LocalLights,
        .ReflectionProbes = ActiveScene.ReflectionProbes,
        .RayInstances = {},
        .AssetContentRevision = AssetCache.GetContentRevision(),
    };
    Inputs.Objects.reserve(ActiveScene.Objects.size());
    std::ranges::transform(ActiveScene.Objects, std::back_inserter(Inputs.Objects), AsProbesSee);
    for (const rhi::AccelerationStructureInstance& Instance : RayScene.Instances) {
        if ((Instance.Mask & (RayMaskStatic | RayMaskLightSource)) != 0u) {
            Inputs.RayInstances.emplace_back(Instance.CustomIndex, Instance.Mask);
        }
    }
    return Inputs;
}

u32 Renderer::ImplState::CountGiFramesToSettle() const noexcept {
    const RenderGiSettings& Gi = ActiveScene.PostProcess.Gi;
    return ProbeGi.Active ? CountGiSettleFrames(ProbeGi.TotalProbes, Gi.ProbesPerFrame, Gi.HistoryWeight) : 0u;
}

void Renderer::ImplState::CountSettledGiFrame() {
    if (!ProbeGi.Active) {
        return;
    }
    if (!ProbeGi.SettledLight) {
        ProbeGi.SettledLight = GatherProbeGiLightInputs();
    }
    ++ProbeGi.SettledFrames;
}

// Says once which volumes get no probes, and again when that changes.
void Renderer::ImplState::ReportUnlitGiVolumes(std::span<const u32> Selected) {
    std::vector<GiVolumeKey> Unlit;
    for (u32 Index = 0; Index < ActiveScene.GiVolumes.size(); ++Index) {
        if (!std::ranges::contains(Selected, Index)) {
            Unlit.push_back(MakeGiVolumeKey(ActiveScene.GiVolumes[Index]));
        }
    }
    if (Unlit == ProbeGi.UnlitVolumes) {
        return;
    }
    for (const GiVolumeKey& Volume : Unlit) {
        PLANA_LOG_WARN(
            "The GI volume at ({:.1f}, {:.1f}, {:.1f}) is off: it needs {} probes, and all volumes together get {} "
            "probes and {} volumes. A larger probe_spacing_m needs fewer",
            Volume.WorldPosition[0],
            Volume.WorldPosition[1],
            Volume.WorldPosition[2],
            ComputeGiVolumeLayout(Volume.HalfExtentsM, Volume.ProbeSpacingM).GetProbeCount(),
            interop::GiMaxProbes,
            interop::GiMaxVolumes
        );
    }
    ProbeGi.UnlitVolumes = std::move(Unlit);
}

// The keys tell whether the probes can keep what they gathered.
std::vector<GiVolumeKey> Renderer::ImplState::LayOutGiVolumes(const CameraData& Camera) {
    std::vector<GiVolumeKey> Keys;
    ProbeGi.CpuVolumes.clear();
    ProbeGi.TotalProbes = 0;
    const std::vector<u32> Selected = SelectGiVolumes(ActiveScene.GiVolumes);
    ReportUnlitGiVolumes(Selected);
    for (const u32 Index : Selected) {
        const RenderGiVolume& Volume = ActiveScene.GiVolumes[Index];
        const GiVolumeLayout Layout = ComputeGiVolumeLayout(Volume.HalfExtentsM, Volume.ProbeSpacingM);
        const core::Vec3 Center = Volume.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        GpuGiVolume Gpu{};
        Gpu.Origin = core::Vec4{Center + Layout.FirstProbeOffsetM, 0.0f};
        Gpu.Spacing = core::Vec4{Layout.ProbeSpacingM, 0.0f};
        Gpu.CountsAndFirst = {Layout.ProbeCounts[0], Layout.ProbeCounts[1], Layout.ProbeCounts[2], ProbeGi.TotalProbes};
        ProbeGi.CpuVolumes.push_back(Gpu);
        ProbeGi.TotalProbes += Layout.GetProbeCount();
        Keys.push_back(MakeGiVolumeKey(Volume));
    }
    return Keys;
}

bool Renderer::ImplState::EnsureProbeGiResources(u32 AtlasRows) {
    const usize ProbeCount = ProbeGi.TotalProbes;
    const usize IrradianceTexels = static_cast<usize>(interop::GiIrradianceTexels) * interop::GiIrradianceTexels;
    const usize DistanceTexels = static_cast<usize>(interop::GiDistanceTexels) * interop::GiDistanceTexels;
    const usize Rays = static_cast<usize>(ProbeGi.Update.ProbeCount) * ProbeGi.RaysPerProbe;
    return EnsureStorageBuffer(
               ProbeGi.Irradiance,
               ProbeCount * IrradianceTexels * sizeof(core::Vec4),
               "GiIrradiance"
           ) &&
        EnsureStorageBuffer(ProbeGi.Distance, ProbeCount * DistanceTexels * sizeof(core::Vec2), "GiDistance") &&
        EnsureStorageBuffer(ProbeGi.ProbeStates, ProbeCount * sizeof(core::Vec4), "GiProbeStates") &&
        EnsureStorageBuffer(ProbeGi.Rays, std::max<usize>(Rays, 1u) * sizeof(core::Vec4), "GiRays") &&
        EnsureProbeGiAtlas(
               ProbeGi.IrradianceAtlas,
               AtlasRows,
               interop::GiIrradianceTexels,
               GiIrradianceAtlasFormat,
               "GiIrradianceAtlas"
        ) &&
        EnsureProbeGiAtlas(
               ProbeGi.DistanceAtlas,
               AtlasRows,
               interop::GiDistanceTexels,
               GiDistanceAtlasFormat,
               "GiDistanceAtlas"
        );
}

bool Renderer::ImplState::IsProbeGiMemoryNew() const {
    constexpr rhi::ResourceState NeverWritten = rhi::ResourceState::Undefined;
    return ProbeGi.Irradiance.GetState() == NeverWritten || ProbeGi.Distance.GetState() == NeverWritten ||
        ProbeGi.ProbeStates.GetState() == NeverWritten || ProbeGi.IrradianceAtlas.Texture.GetState() == NeverWritten ||
        ProbeGi.DistanceAtlas.Texture.GetState() == NeverWritten;
}

bool Renderer::ImplState::PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals) {
    ProbeGi.Active = false;
    if (!RayScene.Active || !WantsProbeGi()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::PrepareProbeGi");
    const std::vector<GiVolumeKey> Keys = LayOutGiVolumes(F.Camera);
    if (ProbeGi.TotalProbes == 0u) {
        return true;
    }
    const RenderPostProcessSettings& Post = ActiveScene.PostProcess;
    ProbeGi.RaysPerProbe = RoundGiRaysPerProbe(Post.Advanced.GiRaysPerProbe);
    ProbeGi.Update = ScheduleGiProbeUpdates(ProbeGi.TotalProbes, Post.Gi.ProbesPerFrame, RenderedFrames);
    const u32 AtlasRows = (ProbeGi.TotalProbes + interop::GiAtlasProbesPerRow - 1u) / interop::GiAtlasProbesPerRow;
    for (GpuGiVolume& Volume : ProbeGi.CpuVolumes) {
        Volume.Origin.w = 1.0f / static_cast<f32>(AtlasRows);
    }
    if (!EnsureProbeGiResources(AtlasRows) ||
        !ProbeGi.VolumeRing.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(ProbeGi.CpuVolumes)))) {
        return false;
    }
    ProbeGi.ResetProbes = Keys != ProbeGi.LayoutKeys || IsProbeGiMemoryNew();
    ProbeGi.LayoutKeys = Keys;
    if (ProbeGi.SettledLight && (ProbeGi.ResetProbes || *ProbeGi.SettledLight != GatherProbeGiLightInputs())) {
        ProbeGi.ForgetSettledLight();
    }

    Globals.GiVolumeBufferBindless = ProbeGi.VolumeRing.GetBindlessIndex(F.RingSlot);
    Globals.GiVolumeCount = static_cast<u32>(ProbeGi.CpuVolumes.size());
    Globals.GiIrradianceBindless = ProbeGi.Irradiance.GetIndexForGpuTable();
    Globals.GiDistanceBindless = ProbeGi.Distance.GetIndexForGpuTable();
    Globals.GiIrradianceAtlasBindless = ProbeGi.IrradianceAtlas.Texture.GetIndexForGpuTable();
    Globals.GiDistanceAtlasBindless = ProbeGi.DistanceAtlas.Texture.GetIndexForGpuTable();
    Globals.GiProbeStateBindless = ProbeGi.ProbeStates.GetIndexForGpuTable();
    ProbeGi.Active = true;
    return true;
}

// Reads the probes once for each visible surface, so that overlapping surfaces do not each pay for it.
void Renderer::ImplState::AddGiLookupPass(const FrameState& F) {
    if (!F.RunGiLookup) {
        return;
    }
    AddFullscreenPass(
        "GiLookupPass",
        Pipelines.GiLookupPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            GiLookupPushConstants Push{};
            Push.GlobalsBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
            SetViewShape(Push, F);
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.NormalRoughnessBindless = Builder.ReadTexture(Targets.PrepassNormalRoughness);
            ReadProbeGi(Builder);
            Builder.WriteOverColor(Targets.GiLookup);
            return Push;
        }
    );
}

void Renderer::ImplState::AddProbeGiPasses(FrameState& F) {
    if (!ProbeGi.Active || (ProbeGi.SettledLight && ProbeGi.SettledFrames + 1u >= CountGiFramesToSettle())) {
        return;
    }
    GiPushConstants Shared{};
    Shared.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Shared.TotalProbes = ProbeGi.TotalProbes;
    Shared.FirstProbe = ProbeGi.Update.FirstProbe;
    Shared.ProbeCount = ProbeGi.Update.ProbeCount;
    Shared.RayRotation = GiRayRotation(RenderedFrames);
    Shared.HistoryWeight = ActiveScene.PostProcess.Gi.HistoryWeight;
    Shared.FastHistoryWeight = ActiveScene.PostProcess.Advanced.GiFastHistoryWeight;
    Shared.RaysPerProbe = ProbeGi.RaysPerProbe;
    Shared.Exposure = std::exp2(-ActiveScene.PostProcess.CameraExposureEv100);
    const u32 ProbeCount = ProbeGi.Update.ProbeCount;

    if (ProbeGi.ResetProbes) {
        Graph.AddPass(
            "GiResetProbesPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(ProbeGi.Irradiance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(ProbeGi.Distance, rhi::ResourceState::TransferDestination);
                Builder.WriteBuffer(ProbeGi.ProbeStates, rhi::ResourceState::TransferDestination);
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(ProbeGi.Irradiance.GetHandle(), 0u, ProbeGi.Irradiance.GetSizeBytes(), 0u);
                PassCommand.FillBufferU32(ProbeGi.Distance.GetHandle(), 0u, ProbeGi.Distance.GetSizeBytes(), 0u);
                PassCommand.FillBufferU32(ProbeGi.ProbeStates.GetHandle(), 0u, ProbeGi.ProbeStates.GetSizeBytes(), 0u);
            }
        );
        for (GraphTexture* Atlas : {&ProbeGi.IrradianceAtlas.Texture, &ProbeGi.DistanceAtlas.Texture}) {
            Graph.AddPass(
                "GiResetAtlasPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteClearedColor(*Atlas, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                },
                [](rhi::CommandList&) {}
            );
        }
    }
    const auto AddAtlasPass = [&](const char* Name,
                                  GraphBuffer& Source,
                                  ProbeGiAtlas& Target,
                                  rhi::GraphicsPipelineHandle Pipeline,
                                  u32 TexelsPerProbe) {
        const u32 TileSize = TexelsPerProbe + 2u;
        const u32 Width = interop::GiAtlasProbesPerRow * TileSize;
        const u32 Height = Target.Rows * TileSize;
        AddFullscreenPass(Name, Pipeline, Width, Height, [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(Source);
            Builder.WriteClearedColor(Target.Texture, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            return Shared;
        });
    };
    const auto AddIrradianceAtlasPass = [&] {
        AddAtlasPass(
            "GiIrradianceAtlasPass",
            ProbeGi.Irradiance,
            ProbeGi.IrradianceAtlas,
            Pipelines.GiIrradianceAtlasPipeline,
            interop::GiIrradianceTexels
        );
    };
    // The rays read the light of earlier bounces from the atlas.
    if (ProbeGi.AtlasExposure != Shared.Exposure) {
        AddIrradianceAtlasPass();
        ProbeGi.AtlasExposure = Shared.Exposure;
    }
    Graph.AddPass(
        "GiTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            ReadRayHitGeometry(F, Builder);
            Push.RayBufferBindless = Builder.WriteBuffer(ProbeGi.Rays);
            return Push;
        },
        [this, ProbeCount](rhi::CommandList& PassCommand, const GiPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.GiTracePipeline);
            PassCommand.PushComputeConstants(Pipelines.GiTracePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(Push.RaysPerProbe / interop::GiRayGroupSize, ProbeCount);
        }
    );
    AddComputePass(
        "GiIrradianceBlendPass",
        Pipelines.GiIrradianceBlendPipeline,
        core::UVec3{1u, ProbeCount, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.ReadBuffer(ProbeGi.ProbeStates);
            Builder.WriteBuffer(ProbeGi.Irradiance);
            return Push;
        }
    );
    AddComputePass(
        "GiDistanceBlendPass",
        Pipelines.GiDistanceBlendPipeline,
        core::UVec3{1u, ProbeCount, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.ReadBuffer(ProbeGi.ProbeStates);
            Builder.WriteBuffer(ProbeGi.Distance);
            return Push;
        }
    );
    AddComputePass(
        "GiRelocatePass",
        Pipelines.GiRelocatePipeline,
        core::UVec3{(ProbeCount + 31u) / 32u, 1u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            GiPushConstants Push = Shared;
            Push.RayBufferBindless = Builder.ReadBuffer(ProbeGi.Rays);
            Builder.WriteBuffer(ProbeGi.ProbeStates);
            return Push;
        }
    );
    AddIrradianceAtlasPass();
    AddAtlasPass(
        "GiDistanceAtlasPass",
        ProbeGi.Distance,
        ProbeGi.DistanceAtlas,
        Pipelines.GiDistanceAtlasPipeline,
        interop::GiDistanceTexels
    );
    if (DrawsOnlyLight) {
        // Nothing reads the light in this frame, so without this the graph would drop the passes above.
        Graph.AddPass(
            "KeepProbeLightPass",
            [&](RenderGraph::PassBuilder& Builder) {
                ReadProbeGi(Builder);
                Builder.MarkSideEffect();
            },
            [](rhi::CommandList&) {}
        );
    }
}

}  // namespace plana::render
