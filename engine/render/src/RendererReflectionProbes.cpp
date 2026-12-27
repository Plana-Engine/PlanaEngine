#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::DestroyReflectionProbeTextures() {
    Probes.FaceColor.Destroy(RhiDevice);
    Probes.FaceVelocity.Destroy(RhiDevice);
    Probes.FaceDepth.Destroy(RhiDevice);
    Probes.CaptureCube.Destroy(RhiDevice);
    Probes.SourceCube.Destroy(RhiDevice);
    for (ReflectionProbeSlot& Slot : Probes.Slots) {
        Slot.Irradiance.Destroy(RhiDevice);
        Slot.Prefiltered.Destroy(RhiDevice);
        Slot = ReflectionProbeSlot{};
    }
}

bool Renderer::ImplState::EnsureReflectionProbeTargets(u32 Resolution) {
    if (Probes.FaceColor.IsValid()) {
        if (Probes.Resolution == Resolution) {
            return true;
        }
        DestroyReflectionProbeTextures();
    }
    Probes.Resolution = Resolution;
    const auto Create =
        [&](GraphTexture& Target, rhi::Format Format, rhi::TextureUsage Usage, bool Cube, u32 Mips, const char* Name) {
            return Target.Create(
                RhiDevice,
                rhi::TextureDescription{
                    .Width = Probes.Resolution,
                    .Height = Probes.Resolution,
                    .MipLevels = Mips,
                    .ArrayLayers = Cube ? 6u : 1u,
                    .Dimension = Cube ? rhi::TextureDimension::TextureCube : rhi::TextureDimension::Texture2D,
                    .PixelFormat = Format,
                    .Usage = Usage,
                    .DebugName = Name,
                },
                LinearClampSampler
            );
        };
    constexpr rhi::Format Hdr = rhi::Format::RGBA16Float;
    constexpr rhi::TextureUsage Color = rhi::TextureUsage::ColorAttachment;
    constexpr rhi::TextureUsage ColorSampled = Color | rhi::TextureUsage::Sampled;
    constexpr rhi::TextureUsage Depth = rhi::TextureUsage::DepthStencilAttachment;
    if (!Create(Probes.FaceColor, Hdr, ColorSampled, false, 1u, "ReflectionProbeFaceColor") ||
        !Create(Probes.FaceVelocity, rhi::Format::RG16Float, Color, false, 1u, "ReflectionProbeFaceVelocity") ||
        !Create(Probes.FaceDepth, rhi::Format::D32Float, Depth, false, 1u, "ReflectionProbeFaceDepth") ||
        !Create(Probes.CaptureCube, Hdr, ColorSampled, true, 1u, "ReflectionProbeCaptureCube") ||
        !Create(
            Probes.SourceCube,
            Hdr,
            ColorSampled,
            true,
            LightSourceCubeMips(Probes.Resolution),
            "ReflectionProbeSourceCube"
        )) {
        PLANA_LOG_ERROR("Failed to create the reflection probe capture targets");
        DestroyReflectionProbeTextures();
        return false;
    }
    return true;
}

bool Renderer::ImplState::EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot) {
    if (Slot.Irradiance.IsValid() && Slot.Prefiltered.IsValid()) {
        return true;
    }
    const auto CreateCube = [&](GraphTexture& Target, u32 Dimension, u32 Mips, const char* Name) {
        return Target.Create(
            RhiDevice,
            rhi::TextureDescription{
                .Width = Dimension,
                .Height = Dimension,
                .MipLevels = Mips,
                .ArrayLayers = 6,
                .Dimension = rhi::TextureDimension::TextureCube,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = Name,
            },
            LinearClampSampler
        );
    };
    if (!CreateCube(Slot.Irradiance, IrradianceCubeDimension, 1u, "ReflectionProbeIrradianceCube") ||
        !CreateCube(Slot.Prefiltered, Probes.Resolution / 2u, PrefilterCubeMips, "ReflectionProbePrefilteredCube")) {
        PLANA_LOG_ERROR("Failed to create reflection probe cubemaps");
        return false;
    }
    return true;
}

void Renderer::ImplState::UpdateReflectionProbeContentRevision(const core::Vec3& DirectionToSun) {
    const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
    const std::array Values{
        DirectionToSun.x,
        DirectionToSun.y,
        DirectionToSun.z,
        Environment.SunColor.x * Environment.SunIntensity,
        Environment.SunColor.y * Environment.SunIntensity,
        Environment.SunColor.z * Environment.SunIntensity,
        Environment.SkyIntensity,
        // In steps, or every frame of a change in the weather would start the captures over.
        std::round(Environment.CloudCover * 8.0f),
        std::round(Environment.CloudTransmittance * 16.0f),
        Environment.SkyZenithColor.x,
        Environment.SkyZenithColor.y,
        Environment.SkyZenithColor.z,
        Environment.SkyHorizonColor.x,
        Environment.SkyHorizonColor.y,
        Environment.SkyHorizonColor.z,
        Environment.GroundColor.x,
        Environment.GroundColor.y,
        Environment.GroundColor.z,
        static_cast<f32>(Ibl.FinishedRefreshes),
        static_cast<f32>(ActiveScene.Objects.size()),
        static_cast<f32>(ActiveScene.LocalLights.size()),
        ProbeGi.Active ? 1.0f : 0.0f,
    };
    u64 Signature = 0xCBF29CE484222325ULL;
    for (const f32 Value : Values) {
        Signature = (Signature ^ std::bit_cast<u32>(Value)) * 0x100000001B3ULL;
    }
    const bool GiStartsOver = ProbeGi.Active && ProbeGi.ResetProbes;
    if (AssetCache.GetLastFrameUploadedBytes() > 0u || Signature != Probes.ContentSignature || GiStartsOver) {
        ++Probes.ContentRevision;
        Probes.ContentSignature = Signature;
        Probes.QuietFrames = 0;
        Probes.GiSettleStep = 0;
        return;
    }
    ++Probes.QuietFrames;
    // Captures show the light of the GI, which gathers over many frames, so they follow it until it has settled.
    if (const u32 Step = ComputeGiSettleStep(Probes.QuietFrames); Step != Probes.GiSettleStep) {
        ++Probes.ContentRevision;
        Probes.GiSettleStep = Step;
    }
}

// Counts up while the light of the GI settles: after 8 updates of each GI probe, then after 16, 32, 64 and 128.
u32 Renderer::ImplState::ComputeGiSettleStep(u32 QuietFrames) const {
    constexpr u32 FirstStepUpdates = 8;
    constexpr u32 LastStep = 5;
    if (!ProbeGi.Active || ProbeGi.Update.ProbeCount == 0u) {
        return 0;
    }
    const u32 FramesPerUpdate = (ProbeGi.TotalProbes + ProbeGi.Update.ProbeCount - 1u) / ProbeGi.Update.ProbeCount;
    return std::min(static_cast<u32>(std::bit_width(QuietFrames / (FirstStepUpdates * FramesPerUpdate))), LastStep);
}

void Renderer::ImplState::PrepareReflectionProbes(
    const CameraData& Camera,
    u32 RingSlot,
    const core::Vec3& DirectionToSun,
    GpuSceneGlobals& Globals
) {
    Probes.Capture = ReflectionProbeCapturePlan{};
    Probes.CpuProbes.clear();
    const std::vector<RenderReflectionProbe>& SceneProbes = ActiveScene.ReflectionProbes;
    if (SceneProbes.empty() || !EnsureReflectionProbeTargets(ActiveScene.PostProcess.ReflectionProbeResolution)) {
        return;
    }
    UpdateReflectionProbeContentRevision(DirectionToSun);
    const std::vector<u32> Order = OrderReflectionProbes(SceneProbes, Camera.WorldOrigin);
    ReportProbesWithoutRoom();
    const std::vector<u32> SlotOfOrder = AssignReflectionProbeSlots(SceneProbes, Order, Probes.SlotEntityIds);
    CaptureChosenProbe(Camera, RingSlot, Globals);
    ChooseMostOutdatedProbe(Order, SlotOfOrder);
    const f32 Ev100 = ActiveScene.PostProcess.CameraExposureEv100;
    for (usize OrderIndex = 0; OrderIndex < Order.size(); ++OrderIndex) {
        const RenderReflectionProbe& Probe = SceneProbes[Order[OrderIndex]];
        const ReflectionProbeSlot& Slot = Probes.Slots[SlotOfOrder[OrderIndex]];
        if (Slot.CapturedKey == 0 || Slot.CapturedEntityId != Probe.EntityId) {
            continue;
        }
        const core::Vec3 Center = Probe.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        Probes.CpuProbes.push_back(
            GpuReflectionProbe{
                .CenterAndBlendDistance = core::Vec4{Center, std::max(Probe.BlendDistanceM, 0.01f)},
                .HalfExtents = core::Vec4{Probe.HalfExtentsM, std::exp2(Slot.CapturedEv100 - Ev100)},
                .PrefilteredCubeBindless = Slot.Prefiltered.GetIndexForGpuTable(),
                .IrradianceCubeBindless = Slot.Irradiance.GetIndexForGpuTable(),
            }
        );
    }
    if (Probes.CpuProbes.empty()) {
        return;
    }
    if (!Probes.ProbeRing.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Probes.CpuProbes)))) {
        return;
    }
    Globals.ReflectionProbeBufferBindless = Probes.ProbeRing.GetBindlessIndex(RingSlot);
    Globals.ReflectionProbeCount = static_cast<u32>(Probes.CpuProbes.size());
}

void Renderer::ImplState::ReportProbesWithoutRoom() {
    const usize ProbeCount = ActiveScene.ReflectionProbes.size();
    const bool NoRoom = ProbeCount > MaxReflectionProbes;
    if (NoRoom && !Probes.ReportedNoRoom) {
        PLANA_LOG_WARN(
            "The scene has {} reflection probes; only the {} nearest to the camera light it at a time",
            ProbeCount,
            MaxReflectionProbes
        );
    }
    Probes.ReportedNoRoom = NoRoom;
}

const RenderReflectionProbe* Renderer::ImplState::FindProbeToCapture() const {
    if (!Probes.EntityIdToCapture) {
        return nullptr;
    }
    const auto Found =
        std::ranges::find(ActiveScene.ReflectionProbes, *Probes.EntityIdToCapture, &RenderReflectionProbe::EntityId);
    return Found == ActiveScene.ReflectionProbes.end() ? nullptr : &*Found;
}

void Renderer::ImplState::CaptureChosenProbe(const CameraData& Camera, u32 RingSlot, const GpuSceneGlobals& Globals) {
    const RenderReflectionProbe* const Probe = FindProbeToCapture();
    Probes.EntityIdToCapture.reset();
    if (Probe == nullptr) {
        return;
    }
    const auto SlotEntityId = std::ranges::find(Probes.SlotEntityIds, Probe->EntityId);
    if (SlotEntityId == Probes.SlotEntityIds.end()) {
        return;
    }
    const auto SlotIndex = static_cast<u32>(SlotEntityId - Probes.SlotEntityIds.begin());
    ReflectionProbeSlot& Slot = Probes.Slots[SlotIndex];
    if (!EnsureReflectionProbeSlotTextures(Slot)) {
        return;
    }
    PlanReflectionProbeCapture(Camera, SlotIndex, Probe->WorldPosition.ToCameraRelative(Camera.WorldOrigin));
    Probes.Capture.Active = UploadReflectionProbeFaceGlobals(RingSlot, Globals);
    if (!Probes.Capture.Active) {
        return;
    }
    Probes.FramesSinceCapture = 0;
    ++Probes.CapturesDone;
    Slot.CapturedKey = ComputeReflectionProbeCaptureKey(*Probe, Probes.ContentRevision);
    Slot.CapturedEntityId = Probe->EntityId;
    Slot.LastCaptureNumber = Probes.CapturesDone;
    Slot.CapturedEv100 = ActiveScene.PostProcess.CameraExposureEv100;
}

// At most one probe is captured in a frame: of those whose light is out of date, the one that has waited longest. It is
// chosen a frame ahead, as the shadows of the lamps around it come before everything else of its frame.
void Renderer::ImplState::ChooseMostOutdatedProbe(std::span<const u32> Order, std::span<const u32> SlotOfOrder) {
    if (Probes.QuietFrames < ProbeQuietFramesBeforeCapture &&
        Probes.FramesSinceCapture < ProbeMaxFramesBetweenCaptures) {
        ++Probes.FramesSinceCapture;
        return;
    }
    u32 OldestCapture = std::numeric_limits<u32>::max();
    for (usize OrderIndex = 0; OrderIndex < Order.size(); ++OrderIndex) {
        const RenderReflectionProbe& Probe = ActiveScene.ReflectionProbes[Order[OrderIndex]];
        const ReflectionProbeSlot& Slot = Probes.Slots[SlotOfOrder[OrderIndex]];
        const bool Captured = Slot.CapturedEntityId == Probe.EntityId;
        const u32 LastCaptureNumber = Captured ? Slot.LastCaptureNumber : 0u;
        const bool OutOfDate =
            !Captured || Slot.CapturedKey != ComputeReflectionProbeCaptureKey(Probe, Probes.ContentRevision);
        if (OutOfDate && LastCaptureNumber < OldestCapture) {
            Probes.EntityIdToCapture = Probe.EntityId;
            OldestCapture = LastCaptureNumber;
        }
    }
    if (!Probes.EntityIdToCapture) {
        Probes.FramesSinceCapture = std::min(Probes.FramesSinceCapture + 1u, ProbeMaxFramesBetweenCaptures);
    }
}

void Renderer::ImplState::PlanReflectionProbeCapture(
    const CameraData& Camera,
    u32 SlotIndex,
    const core::Vec3& Center
) {
    constexpr f32 NearPlane = 0.05f;
    const f32 FarPlane = std::max(Camera.FarPlane, 100.0f);
    const f32 TangentHalfFov = 1.0f + (2.0f / static_cast<f32>(Probes.Resolution));
    const core::Mat4 Projection = glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, FarPlane);
    Probes.Capture.Active = true;
    Probes.Capture.SlotIndex = SlotIndex;
    Probes.Capture.Center = Center;
    Probes.Capture.NearFarTangent = core::Vec3{NearPlane, FarPlane, TangentHalfFov};
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        Probes.Capture.FaceViewProj[Face] = Projection * BuildCubeFaceView(Face, Center);
        Probes.Capture.FaceRotationViewProj[Face] = Projection * BuildCubeFaceView(Face, core::Vec3{0.0f, 0.0f, 0.0f});
    }
}

bool Renderer::ImplState::UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals) {
    const ReflectionProbeCapturePlan& Capture = Probes.Capture;
    const f32 Dimension = static_cast<f32>(Probes.Resolution);
    u32 LocalLightBuffer = MainGlobals.LocalLightBufferBindless;
    if (!Probes.CpuLocalLights.empty()) {
        if (!Probes.LocalLightRing.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Probes.CpuLocalLights)))) {
            return false;
        }
        LocalLightBuffer = Probes.LocalLightRing.GetBindlessIndex(RingSlot);
    }
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        GpuSceneGlobals FaceGlobals = MainGlobals;
        FaceGlobals.LocalLightBufferBindless = LocalLightBuffer;
        FaceGlobals.CameraRelativeViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.UnjitteredViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.PreviousUnjitteredViewProj = Capture.FaceViewProj[Face];
        FaceGlobals.InverseViewProj = glm::inverse(Capture.FaceRotationViewProj[Face]);
        FaceGlobals.CameraRelativeView = BuildCubeFaceView(Face, Capture.Center);
        FaceGlobals.ViewportSizeAndInverse = core::Vec4{Dimension, Dimension, 1.0f / Dimension, 1.0f / Dimension};
        FaceGlobals.CameraParams =
            core::Vec4{Capture.NearFarTangent.x, Capture.NearFarTangent.y, Capture.NearFarTangent.z, 1.0f};
        FaceGlobals.CameraOrthographic = 0;
        FaceGlobals.ViewMode = VisualizationMode::Lit;
        FaceGlobals.MaterialMipBias = 0.0f;
        FaceGlobals.LightSourceShare = 0.0f;
        FaceGlobals.ClusterTilesX = 0;
        FaceGlobals.ShadingEyePosition = core::Vec4{Capture.Center, 0.0f};
        if (!Probes.FaceGlobals[Face].Upload(RhiDevice, RingSlot, std::as_bytes(std::span(&FaceGlobals, 1u)))) {
            return false;
        }
    }
    return true;
}

void Renderer::ImplState::AddReflectionProbeCapturePasses(FrameState& F) {
    LastStats.ReflectionProbes = static_cast<u32>(Probes.CpuProbes.size());
    LastStats.ReflectionProbeCaptures = Probes.CapturesDone;
    if (!Probes.Capture.Active) {
        return;
    }
    LastStats.ReflectionProbeCaptured = true;

    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        const u32 FaceGlobalsBindless = Probes.FaceGlobals[Face].GetBindlessIndex(F.RingSlot);
        Graph.AddPass(
            "ReflectionProbeFacePass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteClearedColor(Probes.FaceColor, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
                Builder.WriteClearedColor(Probes.FaceVelocity, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteClearedDepth(Probes.FaceDepth);
                ReadShadowMaps(F, Builder);
                ReadIndirectDraws(F, Builder);
                PbrPushConstants Push = ReadPbrGeometry(F, Builder);
                Push.GlobalsBufferBindless = FaceGlobalsBindless;
                return Push;
            },
            [this, &F, Face](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
                PassCommand.SetSceneViewport(Probes.Resolution, Probes.Resolution);
                const u32 BucketIndex = IndirectBucketProbeFace0 + Face;
                DrawIndirectBucket(PassCommand, F, Pipelines.ReflectionProbeFacePipeline, Push, BucketIndex);
                SkyboxPushConstants SkyPush{};
                SkyPush.GlobalsBufferBindless = Push.GlobalsBufferBindless;
                DrawFullscreen(PassCommand, Pipelines.SkyboxPipeline, Probes.Resolution, Probes.Resolution, SkyPush);
                ++LastStats.DrawCalls;
            }
        );

        AddFullscreenPass(
            "ReflectionProbeCopyPass_" + std::to_string(Face),
            Pipelines.ReflectionProbeCapturePipeline,
            Probes.Resolution,
            Probes.Resolution,
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverColorSubresource(Probes.CaptureCube, 0u, Face);
                ReflectionProbeCapturePushConstants Push{};
                Push.FaceViewProj = Probes.Capture.FaceRotationViewProj[Face];
                Push.Step = ReflectionProbeCaptureStep::CopyFace;
                Push.FaceIndex = Face;
                Push.SourceBindless = Builder.ReadTexture(Probes.FaceColor);
                Push.TargetDimension = Probes.Resolution;
                return Push;
            }
        );
    }
    AddReflectionProbeFilterPasses();
}

void Renderer::ImplState::AddReflectionProbeFilterPasses() {
    ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];

    for (u32 Mip = 0; Mip < LightSourceCubeMips(Probes.Resolution); ++Mip) {
        const u32 MipDimension = std::max(1u, Probes.Resolution >> Mip);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddFullscreenPass(
                "ReflectionProbeSourcePass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                Pipelines.ReflectionProbeCapturePipeline,
                MipDimension,
                MipDimension,
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteOverColorSubresource(Probes.SourceCube, Mip, Face);
                    ReflectionProbeCapturePushConstants Push{};
                    Push.Step = ReflectionProbeCaptureStep::Downsample;
                    Push.FaceIndex = Face;
                    Push.SourceBindless = Builder.ReadTexture(Probes.CaptureCube);
                    Push.TargetDimension = MipDimension;
                    return Push;
                }
            );
        }
    }

    const auto AddBakePass = [&](std::string Name,
                                 GraphTexture& Target,
                                 u32 Mip,
                                 u32 Face,
                                 u32 Dimension,
                                 const IblBakePushConstants& Bake) {
        AddFullscreenPass(
            std::move(Name),
            Pipelines.IblCubeBakePipeline,
            Dimension,
            Dimension,
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverColorSubresource(Target, Mip, Face);
                IblBakePushConstants Push = Bake;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = Builder.ReadTexture(Probes.SourceCube);
                Push.SampleCount = ActiveScene.PostProcess.Advanced.SkyLightSampleCount * 4u;
                // The room around a probe holds lamps and their highlights, as a sky photo holds the sun.
                Push.PanoramaCubeDimension = Probes.Resolution;
                return Push;
            }
        );
    };
    IblBakePushConstants IrradianceBake{};
    IrradianceBake.Mode = IblBakeMode::Irradiance;
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        AddBakePass(
            "ReflectionProbeIrradiancePass_" + std::to_string(Face),
            Slot.Irradiance,
            0u,
            Face,
            IrradianceCubeDimension,
            IrradianceBake
        );
    }
    for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
        IblBakePushConstants PrefilterBake{};
        PrefilterBake.Mode = IblBakeMode::Prefilter;
        PrefilterBake.SunDirectionAndRoughness.w = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddBakePass(
                "ReflectionProbePrefilterPass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                Slot.Prefiltered,
                Mip,
                Face,
                std::max(1u, (Probes.Resolution / 2u) >> Mip),
                PrefilterBake
            );
        }
    }

    Graph.AddPass(
        "ReflectionProbeFinishPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(Slot.Irradiance);
            Builder.ReadTexture(Slot.Prefiltered);
            Builder.MarkSideEffect();
        },
        [](rhi::CommandList&) {}
    );
}

}  // namespace plana::render
