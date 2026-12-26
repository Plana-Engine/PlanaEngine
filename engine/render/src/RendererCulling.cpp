#include "RendererState.h"

namespace plana::render {

namespace {

core::UVec2 HalfSizeRoundedUp(core::UVec2 Size) {
    return (Size + 1u) / 2u;
}

}  // namespace

void Renderer::ImplState::LayOutDepthPyramid(core::UVec2 ViewSize) {
    core::UVec2 Size = HalfSizeRoundedUp(ViewSize);
    Occlusion.LevelCount = 0;
    Occlusion.DepthPyramidTexels = 0;
    while (Occlusion.LevelCount < MaxDepthPyramidLevels) {
        Occlusion.LevelOffsets[Occlusion.LevelCount] = Occlusion.DepthPyramidTexels;
        Occlusion.LevelSizes[Occlusion.LevelCount] = Size;
        Occlusion.DepthPyramidTexels += Size.x * Size.y;
        ++Occlusion.LevelCount;
        if (Size == core::UVec2{1u, 1u}) {
            return;
        }
        Size = HalfSizeRoundedUp(Size);
    }
}

bool Renderer::ImplState::PrepareOcclusionCulling(const FrameState& F) {
    GraphBuffer& Stats = Occlusion.Stats[F.RingSlot];
    std::array<u32, 2> Counters{};
    if (Stats.IsValid() && RhiDevice.ReadbackBufferData(Stats.GetHandle(), Counters.data(), sizeof(Counters))) {
        Occlusion.LastOccluded = Counters[0];
        Occlusion.LastLateDrawn = Counters[1];
    }
    const usize VisibilityBytes = F.PbrInstanceCount * sizeof(u32);
    if (Occlusion.Visibility.GetSizeBytes() < VisibilityBytes &&
        !EnsureStorageBuffer(
            Occlusion.Visibility,
            std::max<usize>(VisibilityBytes * 2u, 4096u),
            "OcclusionVisibility"
        )) {
        return false;
    }
    LayOutDepthPyramid(core::UVec2{F.ViewW, F.ViewH});

    GpuOcclusionCullParams Params{};
    Params.FrustumPlanes = F.CameraPlanes;
    Params.ViewProj = F.UnjitteredViewProj;
    Params.InstanceCount = F.PbrInstanceCount;
    Params.IndirectSliceCapacity = F.PbrInstanceCount;
    Params.DepthPyramidLevelCount = Occlusion.LevelCount;
    Params.DepthSize = F.ViewSize;
    Params.DepthPyramidBaseSize = Occlusion.LevelSizes[0];
    Params.FirstEarlyView = interop::IndirectViewMain0;
    Params.FirstLateView = interop::IndirectViewMainLate0;
    for (u32 Level = 0; Level < Occlusion.LevelOffsets.size(); ++Level) {
        Params.DepthPyramidLevelOffsets[Level / 4u][static_cast<i32>(Level % 4u)] = Occlusion.LevelOffsets[Level];
    }
    return ClearStatsBuffer(Stats, Counters.size(), "OcclusionCullStats") &&
        EnsureStorageBuffer(Occlusion.DepthPyramid, Occlusion.DepthPyramidTexels * sizeof(f32), "DepthPyramid") &&
        Occlusion.Params.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(&Params, 1u)));
}

namespace {

[[nodiscard]] constexpr u32 MainViewCullFilter(u32 MainView) noexcept {
    const bool DoubleSided = (MainView & interop::MainViewDoubleSidedBit) != 0u;
    const bool Toon = (MainView & interop::MainViewToonBit) != 0u;
    const bool AlphaMask = (MainView & interop::MainViewAlphaMaskBit) != 0u;
    return (DoubleSided ? interop::CullFilterDoubleSided : interop::CullFilterSingleSided) |
        (Toon ? interop::CullFilterToon : interop::CullFilterWithoutToon) |
        (AlphaMask ? interop::CullFilterAlphaMask : interop::CullFilterWithoutAlphaMask);
}

[[nodiscard]] constexpr u32 InstanceCullGroups(u32 InstanceCount) noexcept {
    return (InstanceCount + 63u) / 64u;
}

}  // namespace

void Renderer::ImplState::AddCullPasses(FrameState& F) {
    const bool NeedsZeroIndirect = !RhiDevice.GetProperties().SupportsDrawIndirectCount;
    Graph.AddPass(
        "ResetIndirectCountsPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(FrameBuffers.DrawCountBuffers[F.RingSlot], rhi::ResourceState::TransferDestination);
            if (NeedsZeroIndirect) {
                Builder.WriteBuffer(FrameBuffers.IndirectBuffers[F.RingSlot], rhi::ResourceState::TransferDestination);
            }
        },
        [this, &F, NeedsZeroIndirect](rhi::CommandList& PassCommand) {
            const rhi::BufferHandle DrawCounts = FrameBuffers.DrawCountBuffers[F.RingSlot].GetHandle();
            PassCommand.FillBufferU32(DrawCounts, 0, interop::IndirectViewCount * sizeof(u32), 0u);
            if (NeedsZeroIndirect && F.PbrInstanceCount > 0u) {
                const u64 IndirectBytes = static_cast<u64>(F.PbrInstanceCount) * interop::IndirectViewCount *
                    sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.FillBufferU32(FrameBuffers.IndirectBuffers[F.RingSlot].GetHandle(), 0, IndirectBytes, 0u);
            }
        }
    );
    Graph.AddPass(
        "GpuCullInstancesPass",
        [&](RenderGraph::PassBuilder& Builder) {
            CullPushConstants Push{};
            Push.InstanceCount = F.PbrInstanceCount;
            Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
            Push.IndirectBufferBindless = Builder.WriteBuffer(FrameBuffers.IndirectBuffers[F.RingSlot]);
            Push.CountBufferBindless = Builder.WriteBuffer(FrameBuffers.DrawCountBuffers[F.RingSlot]);
            Push.CullingEnabled = ActiveScene.PostProcess.GpuCullingEnabled ? 1u : 0u;
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const CullPushConstants& Push) {
            if (F.PbrInstanceCount > 0u) {
                RecordViewCulling(PassCommand, F, Push);
            }
        }
    );
    if (F.RunOcclusionCulling) {
        AddOcclusionCullEarlyPass(F);
    }
}

void Renderer::ImplState::RecordViewCulling(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    CullPushConstants Push
) {
    PassCommand.BindComputePipeline(Pipelines.CullPipeline);
    const auto CullView = [&](u32 ViewSlot, const std::array<core::Vec4, 6>& FrustumPlanes, u32 FilterFlags) {
        Push.FrustumPlanes = FrustumPlanes;
        Push.CountElementIndex = ViewSlot;
        Push.IndirectBaseOffset = ViewSlot * F.PbrInstanceCount;
        Push.FilterFlags = FilterFlags;
        PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
        PassCommand.Dispatch(InstanceCullGroups(F.PbrInstanceCount), 1, 1);
    };

    const auto CullCasters =
        [&](u32 DepthOnlyView, u32 ShadedView, const std::array<core::Vec4, 6>& FrustumPlanes, u32 FilterFlags) {
            CullView(DepthOnlyView, FrustumPlanes, FilterFlags | interop::CullFilterDepthOnlyCasters);
            CullView(ShadedView, FrustumPlanes, FilterFlags | interop::CullFilterShadedCasters);
        };

    for (u32 Face = 0; Probes.Capture.Active && Face < interop::ProbeFaceViewCount; ++Face) {
        CullView(
            interop::IndirectViewProbeFace0 + Face,
            ExtractFrustumPlanesZo(Probes.Capture.FaceViewProj[Face]),
            interop::CullFilterStaticOnly
        );
    }
    for (u32 Cascade = 0; Cascade < F.ActiveCascadeCount; ++Cascade) {
        std::array<core::Vec4, 6> Planes = ExtractFrustumPlanesZo(F.CascadeMatrices[Cascade]);
        // Casters between the sun and the cascade still throw their shadow into it, so nothing is cut at its near side.
        Planes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
        CullCasters(
            interop::IndirectViewShadowCascade0 + Cascade,
            interop::IndirectViewShadedCascade0 + Cascade,
            Planes,
            interop::CullFilterShadowCasters
        );
    }
    for (u32 Tile = 0; Tile < Shadows.LocalShadowViews.size(); ++Tile) {
        CullCasters(
            interop::IndirectViewLocalShadow0 + Tile,
            interop::IndirectViewShadedLocalShadow0 + Tile,
            Shadows.LocalShadowViews[Tile].Planes,
            interop::CullFilterShadowCasters |
                (Shadows.LocalShadowViews[Tile].SkipLightSources ? interop::CullFilterWithoutLightSources : 0u)
        );
    }

    if (Weather.DrawsSkyCover) {
        std::array<core::Vec4, 6> Planes = ExtractFrustumPlanesZo(Weather.SkyCoverViewProj);
        // What stands higher than the map reaches still keeps the rain off, so nothing is cut at its near side.
        Planes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
        CullCasters(
            interop::IndirectViewSkyCover,
            interop::IndirectViewShadedSkyCover,
            Planes,
            interop::CullFilterShadowCasters | interop::CullFilterStaticOnly | interop::CullFilterStopsRain
        );
    }

    for (u32 MainView = 0; !F.RunOcclusionCulling && MainView < interop::MainViewCount; ++MainView) {
        if (F.MainViewHasInstances[MainView]) {
            CullView(interop::IndirectViewMain0 + MainView, F.CameraPlanes, MainViewCullFilter(MainView));
        }
    }
    if (F.OutlineInstanceCount > 0u) {
        CullView(interop::IndirectViewOutline, F.CameraPlanes, interop::CullFilterOutline);
    }
    if (F.RunSeeThrough || F.RunHairDepth) {
        CullView(interop::IndirectViewHairStencil, F.CameraPlanes, interop::CullFilterHairStencil);
    }
}

OcclusionCullPushConstants Renderer::ImplState::UseOcclusionCullBuffers(
    const FrameState& F,
    RenderGraph::PassBuilder& Builder
) {
    OcclusionCullPushConstants Push{};
    Push.ParamsBufferBindless = Occlusion.Params.GetBindlessIndex(F.RingSlot);
    Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Push.IndirectBufferBindless = Builder.WriteBuffer(FrameBuffers.IndirectBuffers[F.RingSlot]);
    Push.CountBufferBindless = Builder.WriteBuffer(FrameBuffers.DrawCountBuffers[F.RingSlot]);
    Push.StatsBufferBindless = Builder.WriteBuffer(Occlusion.Stats[F.RingSlot]);
    return Push;
}

void Renderer::ImplState::AddOcclusionCullEarlyPass(FrameState& F) {
    LastStats.OcclusionCullingRan = true;
    LastStats.OcclusionCulledInstances = Occlusion.LastOccluded;
    LastStats.OcclusionLateInstances = Occlusion.LastLateDrawn;

    if (Occlusion.Visibility.GetState() == rhi::ResourceState::Undefined) {
        Graph.AddPass(
            "OcclusionVisibilityResetPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(Occlusion.Visibility, rhi::ResourceState::TransferDestination);
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(Occlusion.Visibility.GetHandle(), 0, Occlusion.Visibility.GetSizeBytes(), 1u);
            }
        );
    }

    AddComputePass(
        "OcclusionCullEarlyPass",
        Pipelines.OcclusionCullPipeline,
        core::UVec3{InstanceCullGroups(F.PbrInstanceCount), 1u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            OcclusionCullPushConstants Push = UseOcclusionCullBuffers(F, Builder);
            Push.VisibilityBufferBindless = Builder.ReadBuffer(Occlusion.Visibility);
            Push.Phase = 0u;
            return Push;
        }
    );
}

void Renderer::ImplState::AddOcclusionCullLatePasses(FrameState& F) {
    for (u32 Level = 0; Level < Occlusion.LevelCount; ++Level) {
        DepthPyramidBuildPushConstants LevelPush{};
        LevelPush.Mode = (Level == 0u) ? 0u : 1u;
        LevelPush.SourceOffset = (Level == 0u) ? 0u : Occlusion.LevelOffsets[Level - 1u];
        LevelPush.SourceSize = (Level == 0u) ? core::UVec2{F.ViewW, F.ViewH} : Occlusion.LevelSizes[Level - 1u];
        LevelPush.TargetOffset = Occlusion.LevelOffsets[Level];
        LevelPush.TargetSize = Occlusion.LevelSizes[Level];
        Graph.AddPass(
            "DepthPyramidBuildPass_" + std::to_string(Level),
            [&](RenderGraph::PassBuilder& Builder) {
                DepthPyramidBuildPushConstants Push = LevelPush;
                if (Level == 0u) {
                    Push.SourceDepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
                }
                Push.DepthPyramidBufferBindless = Builder.WriteBuffer(Occlusion.DepthPyramid);
                return Push;
            },
            [this](rhi::CommandList& PassCommand, const DepthPyramidBuildPushConstants& Push) {
                PassCommand.BindComputePipeline(Pipelines.DepthPyramidBuildPipeline);
                PassCommand.PushComputeConstants(Pipelines.DepthPyramidBuildPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((Push.TargetSize[0] + 7u) / 8u, (Push.TargetSize[1] + 7u) / 8u, 1);
            }
        );
    }

    AddComputePass(
        "OcclusionCullLatePass",
        Pipelines.OcclusionCullPipeline,
        core::UVec3{InstanceCullGroups(F.PbrInstanceCount), 1u, 1u},
        [&](RenderGraph::PassBuilder& Builder) {
            OcclusionCullPushConstants Push = UseOcclusionCullBuffers(F, Builder);
            Push.DepthPyramidBufferBindless = Builder.ReadBuffer(Occlusion.DepthPyramid);
            Push.VisibilityBufferBindless = Builder.WriteBuffer(Occlusion.Visibility);
            Push.Phase = 1u;
            return Push;
        }
    );

    Graph.AddPass(
        "DepthStencilPrepassLate",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverDepth(Targets.PrepassDepth);
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            DrawPrepassViews(
                PassCommand,
                F,
                Push,
                SolidPrepassOf(Pipelines),
                MaskedPrepassOf(Pipelines),
                interop::IndirectViewMainLate0
            );
            if (!F.NeedsNormalRoughness()) {
                DrawPrepassHairStencil(PassCommand, F, Push, Pipelines.PrepassHairStencilPipeline);
            }
        }
    );
}

PbrPushConstants Renderer::ImplState::ReadDepthOnlyGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    ReadIndirectDraws(F, Builder);
    PbrPushConstants Push = ReadPbrGeometry(F, Builder);
    Push.PassFlags = interop::PassFlagNoSceneDepth;
    return Push;
}

void Renderer::ImplState::DrawPrepassViews(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const PbrPushConstants& Push,
    const PrepassPipelineSet& Solid,
    const PrepassPipelineSet& Masked,
    u32 FirstView
) {
    PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
    for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
        if (F.MainViewHasInstances[MainView]) {
            const bool DoubleSided = (MainView & interop::MainViewDoubleSidedBit) != 0u;
            const PrepassPipelineSet& Set = (MainView & interop::MainViewAlphaMaskBit) != 0u ? Masked : Solid;
            const rhi::GraphicsPipelineHandle Pipeline = DoubleSided ? Set.DoubleSided : Set.SingleSided;
            DrawIndirectView(PassCommand, F, Pipeline, Push, FirstView + MainView);
        }
    }
}

// Marks the hair in the stencil, for the see-through pass. It comes after all depth, so hidden hair is not marked.
void Renderer::ImplState::DrawPrepassHairStencil(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const PbrPushConstants& Push,
    rhi::GraphicsPipelineHandle Pipeline
) {
    if (F.RunSeeThrough) {
        DrawIndirectView(PassCommand, F, Pipeline, Push, interop::IndirectViewHairStencil);
    }
}

void Renderer::ImplState::AddDepthPrepass(FrameState& F) {
    LastStats.DepthPrepassRendered = true;
    Graph.AddPass(
        "DepthStencilPrepass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepth(Targets.PrepassDepth);
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            DrawPrepassViews(
                PassCommand,
                F,
                Push,
                SolidPrepassOf(Pipelines),
                MaskedPrepassOf(Pipelines),
                interop::IndirectViewMain0
            );
            DrawPrepassCustomSurfaces(
                PassCommand,
                F,
                Push,
                &CustomSurfacePipelineSet::DepthOnly,
                MaskedPrepassOf(Pipelines)
            );
            // With occlusion culling, the late prepass still adds depth.
            if (!F.RunOcclusionCulling && !F.NeedsNormalRoughness()) {
                DrawPrepassHairStencil(PassCommand, F, Push, Pipelines.PrepassHairStencilPipeline);
            }
        }
    );
}

// The depth is complete here, so the material shader runs once per pixel however many surfaces lie behind each other.
void Renderer::ImplState::AddNormalRoughnessPass(FrameState& F) {
    if (!F.NeedsNormalRoughness()) {
        return;
    }
    Graph.AddPass(
        "NormalRoughnessPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverDepth(Targets.PrepassDepth);
            Builder.WriteClearedColor(Targets.PrepassNormalRoughness, core::Vec4{0.0f, 1.0f, 0.0f, 1.0f});
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            const PrepassPipelineSet AtFinalDepth = NormalRoughnessPrepassOf(Pipelines);
            DrawPrepassViews(PassCommand, F, Push, AtFinalDepth, AtFinalDepth, interop::IndirectViewMain0);
            if (F.RunOcclusionCulling) {
                DrawPrepassViews(PassCommand, F, Push, AtFinalDepth, AtFinalDepth, interop::IndirectViewMainLate0);
            }
            DrawPrepassCustomSurfaces(PassCommand, F, Push, &CustomSurfacePipelineSet::NormalRoughness, AtFinalDepth);
            DrawPrepassHairStencil(PassCommand, F, Push, Pipelines.PrepassNormalRoughnessHairStencilPipeline);
        }
    );
}

void Renderer::ImplState::AddPrepassAndOcclusionPasses(FrameState& F) {
    AddDepthPrepass(F);
    if (F.RunOcclusionCulling) {
        AddOcclusionCullLatePasses(F);
    }
    AddNormalRoughnessPass(F);
    AddToonHairDepthPass(F);
    AddToonFaceDepthPass(F);

    AddScreenOcclusionPasses(F);
}

ScreenOcclusionPushConstants Renderer::ImplState::MakeScreenOcclusionSettings(const FrameState& F) const {
    const RenderAmbientOcclusionSettings& AoConfig = ActiveScene.PostProcess.AmbientOcclusion;
    const f32 ContactLengthM = ActiveScene.Environment.ContactShadowLengthM;
    ScreenOcclusionPushConstants Shared{};
    Shared.Flags =
        (AoConfig.Enabled ? ScreenOcclusionFlagAo : 0u) | (ContactLengthM > 0.0f ? ScreenOcclusionFlagContact : 0u);
    Shared.NoiseFrame = (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa)
        ? static_cast<u32>(TemporalFrame() % 64ULL)
        : 0u;
    Shared.InverseResolution = F.InverseViewSize;
    Shared.NearPlane = F.Camera.NearPlane;
    Shared.FarPlane = F.Camera.FarPlane;
    const ViewShape View = F.Camera.ComputeViewShape();
    Shared.HalfSlopeX = View.HalfSlope.x;
    Shared.HalfSlopeY = View.HalfSlope.y;
    Shared.HalfOffsetX = View.HalfOffset.x;
    Shared.HalfOffsetY = View.HalfOffset.y;
    Shared.Orthographic = F.Camera.Orthographic ? 1u : 0u;
    Shared.AoRadiusM = AoConfig.RadiusM;
    Shared.AoFalloffRange = AoConfig.FalloffRangeFraction;
    Shared.AoPower = AoConfig.PowerExponent;
    Shared.AoSliceCount = std::clamp(AoConfig.SliceCount, 1u, 4u);
    Shared.AoStepsPerSlice = std::clamp(AoConfig.StepsPerSlice, 1u, 8u);
    Shared.ContactLengthM = ContactLengthM;
    const core::Vec3 SunView = core::Vec3{F.Camera.ComputeCameraRelativeView() * core::Vec4{F.SafeSun, 0.0f}};
    Shared.SunDirectionView = core::Vec4{glm::normalize(core::Vec3{SunView.x, SunView.y, -SunView.z}), 0.0f};
    Shared.JitterNdc = F.ScreenJitterNdc;
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    Shared.ContactThicknessM = Advanced.ContactShadowThicknessM;
    Shared.ContactThicknessPerM = Advanced.ContactShadowThicknessPerM;
    Shared.ContactStepCount = std::clamp(Advanced.ContactShadowSteps, 1u, 128u);
    return Shared;
}

void Renderer::ImplState::AddScreenOcclusionPasses(FrameState& F) {
    if (!F.RunScreenOcclusion) {
        return;
    }
    LastStats.ScreenOcclusionRendered = true;
    const ScreenOcclusionPushConstants Shared = MakeScreenOcclusionSettings(F);
    AddFullscreenPass(
        "ScreenOcclusionPass",
        Pipelines.ScreenOcclusionPipeline,
        (F.ViewW + 1u) / 2u,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenOcclusionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Builder.WriteOverColor(Targets.ScreenOcclusion[0]);
            return Push;
        }
    );
    AddFullscreenPass(
        "ScreenOcclusionDenoisePass",
        Pipelines.ScreenOcclusionDenoisePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ScreenOcclusionPushConstants Push = Shared;
            Push.DepthBindless = Builder.ReadTexture(Targets.PrepassDepth);
            Push.SourceBindless = Builder.ReadTexture(Targets.ScreenOcclusion[0]);
            Builder.WriteOverColor(Targets.ScreenOcclusion[1]);
            return Push;
        }
    );
}

void Renderer::ImplState::AddToonHairDepthPass(FrameState& F) {
    if (!F.RunHairDepth) {
        return;
    }
    LastStats.HairDepthRendered = true;
    Graph.AddPass(
        "ToonHairDepthPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepth(Targets.ToonHairDepth);
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            DrawIndirectView(PassCommand, F, Pipelines.HairDepthOnlyPipeline, Push, interop::IndirectViewHairStencil);
        }
    );
}

// The face and eyes without the hair, so the see-through pass can tell what the face itself hides.
void Renderer::ImplState::AddToonFaceDepthPass(FrameState& F) {
    if (!F.RunFaceDepth) {
        return;
    }
    Graph.AddPass(
        "ToonFaceDepthPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepth(Targets.ToonFaceDepth);
            return ReadDepthOnlyGeometry(F, Builder);
        },
        [this, &F](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            BindMeshBuffers(PassCommand);
            for (const ExplicitDraw& Draw : F.FaceDepthDraws) {
                DrawExplicitInstance(PassCommand, F, Pipelines.HairDepthOnlyPipeline, Push, Draw.InstanceIndex);
            }
        }
    );
}

}  // namespace plana::render
