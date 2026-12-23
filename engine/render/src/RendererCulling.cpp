#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::PrepareOcclusionCulling(FrameState& F) {
    if (!F.RunOcclusionCulling) {
        return;
    }
    OcclusionCullState& State = Occlusion;
    GraphBuffer& Stats = State.Stats[F.RingSlot];
    std::array<u32, 2> Counters{};
    if (Stats.IsValid() && RhiDevice.ReadbackBufferData(Stats.GetHandle(), Counters.data(), sizeof(Counters))) {
        State.LastOccluded = Counters[0];
        State.LastLateDrawn = Counters[1];
    }
    if (!ClearStatsBuffer(Stats, Counters.size(), "OcclusionCullStats") ||
        !State.Params.Ensure(RhiDevice, sizeof(GpuOcclusionCullParams), "OcclusionCullParams")) {
        F.RunOcclusionCulling = false;
        return;
    }

    if (State.Visibility.GetSizeBytes() < F.PbrInstanceCount * sizeof(u32) || !State.Visibility.IsValid()) {
        const usize Capacity = std::max(F.PbrInstanceCount * 2u, 1024u);
        if (!EnsureStorageBuffer(State.Visibility, Capacity * sizeof(u32), "OcclusionVisibility")) {
            F.RunOcclusionCulling = false;
            return;
        }
    }

    core::UVec2 Size{std::max(1u, (F.ViewW + 1u) / 2u), std::max(1u, (F.ViewH + 1u) / 2u)};
    usize TotalFloats = 0;
    State.LevelCount = 0;
    while (State.LevelCount < MaxDepthPyramidLevels) {
        State.LevelOffsets[State.LevelCount] = static_cast<u32>(TotalFloats);
        State.LevelSizes[State.LevelCount] = Size;
        TotalFloats += static_cast<usize>(Size[0]) * Size[1];
        ++State.LevelCount;
        if (Size[0] == 1u && Size[1] == 1u) {
            break;
        }
        Size = {std::max(1u, (Size[0] + 1u) / 2u), std::max(1u, (Size[1] + 1u) / 2u)};
    }
    if (!EnsureStorageBuffer(State.DepthPyramid, TotalFloats * sizeof(f32), "DepthPyramid")) {
        F.RunOcclusionCulling = false;
        return;
    }

    GpuOcclusionCullParams Params{};
    Params.FrustumPlanes = ExtractFrustumPlanesZo(F.UnjitteredViewProj);
    Params.ViewProj = F.UnjitteredViewProj;
    Params.InstanceCount = F.PbrInstanceCount;
    Params.IndirectSliceCapacity = std::max(1u, F.PbrInstanceCount);
    Params.DepthPyramidLevelCount = State.LevelCount;
    Params.DepthSize = core::Vec2{static_cast<f32>(std::max(1u, F.ViewW)), static_cast<f32>(std::max(1u, F.ViewH))};
    Params.DepthPyramidBaseSize = State.LevelSizes[0];
    Params.FirstEarlyView = interop::IndirectViewMain0;
    Params.FirstLateView = interop::IndirectViewMainLate0;
    for (u32 Level = 0; Level < State.LevelOffsets.size(); ++Level) {
        Params.DepthPyramidLevelOffsets[Level / 4u][static_cast<i32>(Level % 4u)] = State.LevelOffsets[Level];
    }
    State.Params.Upload(RhiDevice, F.RingSlot, &Params, sizeof(Params));
}

namespace {

[[nodiscard]] constexpr u32 MainViewCullFilter(u32 MainView) noexcept {
    const bool DoubleSided = (MainView & interop::MainViewDoubleSidedBit) != 0u;
    const bool Toon = (MainView & interop::MainViewToonBit) != 0u;
    return (DoubleSided ? interop::CullFilterDoubleSided : interop::CullFilterSingleSided) |
        (Toon ? interop::CullFilterToon : interop::CullFilterWithoutToon);
}

}  // namespace

void Renderer::ImplState::DrawIndirectView(
    rhi::CommandList& PassCommand,
    const IndirectViewDraws& Draws,
    rhi::GraphicsPipelineHandle Pipeline,
    const PbrPushConstants& Push,
    u32 ViewSlot
) {
    PassCommand.BindGraphicsPipeline(Pipeline);
    PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
    PassCommand.DrawIndexedIndirectCount(
        FrameBuffers.IndirectBuffers[Draws.RingSlot].GetHandle(),
        static_cast<u64>(ViewSlot) * Draws.SliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
        FrameBuffers.DrawCountBuffers[Draws.RingSlot].GetHandle(),
        ViewSlot * sizeof(u32),
        Draws.InstanceCount
    );
    ++LastStats.DrawCalls;
    LastStats.IndirectDrawMaxCount += Draws.InstanceCount;
}

void Renderer::ImplState::AddCullPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    const std::array<bool, interop::MainViewCount> MainViewHasInstances = F.MainViewHasInstances;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    const bool RunHairDepth = F.RunHairDepth;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;
    bool& GpuCullOn = F.GpuCullOn;

    const bool NeedsZeroIndirect = !RhiDevice.GetProperties().SupportsDrawIndirectCount;
    Graph.AddPass(
        "ResetIndirectCountsPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(FrameBuffers.DrawCountBuffers[RingSlot], rhi::ResourceState::TransferDestination);
            if (NeedsZeroIndirect) {
                Builder.WriteBuffer(FrameBuffers.IndirectBuffers[RingSlot], rhi::ResourceState::TransferDestination);
            }
        },
        [this, RingSlot, NeedsZeroIndirect, PbrInstanceCount](rhi::CommandList& PassCommand) {
            PassCommand.FillBufferU32(
                FrameBuffers.DrawCountBuffers[RingSlot].GetHandle(),
                0,
                interop::IndirectViewCount * sizeof(u32),
                0u
            );
            if (NeedsZeroIndirect && PbrInstanceCount > 0u) {
                const u64 IndirectBytes = static_cast<u64>(PbrInstanceCount) * interop::IndirectViewCount *
                    sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.FillBufferU32(FrameBuffers.IndirectBuffers[RingSlot].GetHandle(), 0, IndirectBytes, 0u);
            }
        }
    );

    IndirectSliceCapacity = std::max(1u, PbrInstanceCount);
    FrameLocalShadowViews = Shadows.LocalShadowViews;
    GpuCullOn = ActiveScene.PostProcess.GpuCullingEnabled;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    Graph.AddPass(
        "GpuCullInstancesPass",
        [&](RenderGraph::PassBuilder& Builder) {
            CullPushConstants Push{};
            Push.InstanceCount = PbrInstanceCount;
            Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[RingSlot]);
            Push.IndirectBufferBindless = Builder.WriteBuffer(FrameBuffers.IndirectBuffers[RingSlot]);
            Push.CountBufferBindless = Builder.WriteBuffer(FrameBuffers.DrawCountBuffers[RingSlot]);
            Push.CullingEnabled = GpuCullOn ? 1u : 0u;
            return Push;
        },
        [this,
         PbrInstanceCount,
         IndirectSliceCapacity,
         ActiveCascadeCount,
         CascadeMatrices,
         UnjitteredViewProj,
         MainViewHasInstances,
         OutlineInstanceCount,
         RunSeeThrough,
         RunHairDepth,
         FrameLocalShadowViews,
         ProbeCapture = Probes.Capture,
         RunOcclusionCulling](rhi::CommandList& PassCommand, const CullPushConstants& Shared) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCommand.BindComputePipeline(Pipelines.CullPipeline);
            const u32 GroupCountX = (PbrInstanceCount + 63u) / 64u;

            for (u32 Face = 0; ProbeCapture.Active && Face < interop::ProbeFaceViewCount; ++Face) {
                const u32 Slot = interop::IndirectViewProbeFace0 + Face;
                CullPushConstants Push = Shared;
                Push.FrustumPlanes = ExtractFrustumPlanesZo(ProbeCapture.FaceViewProj[Face]);
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterStaticOnly;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
                CullPushConstants Push = Shared;
                Push.FrustumPlanes = ExtractFrustumPlanesZo(CascadeMatrices[CascadeIndex]);
                Push.FrustumPlanes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
                Push.CountElementIndex = CascadeIndex;
                Push.IndirectBaseOffset = CascadeIndex * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            const auto CullLocalShadowTile = [&](const LocalShadowView& View, u32 Slot, u32 CasterFilter) {
                CullPushConstants Push = Shared;
                Push.FrustumPlanes = ExtractFrustumPlanesZo(View.ViewProj);
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters | CasterFilter |
                    (View.SkipLightSources ? interop::CullFilterWithoutLightSources : 0u);
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            };
            for (u32 TileIndex = 0; TileIndex < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIndex) {
                const LocalShadowView& View = FrameLocalShadowViews[TileIndex];
                if (View.DrawsStillLayer) {
                    CullLocalShadowTile(
                        View,
                        interop::IndirectViewLocalShadowStill0 + TileIndex,
                        interop::CullFilterStillCasters
                    );
                }
                if (View.DrawsAtlas) {
                    CullLocalShadowTile(
                        View,
                        interop::IndirectViewLocalShadow0 + TileIndex,
                        interop::CullFilterMovingCasters
                    );
                }
            }

            CullPushConstants MainPush = Shared;
            MainPush.FrustumPlanes = ExtractFrustumPlanesZo(UnjitteredViewProj);
            for (u32 MainView = 0; !RunOcclusionCulling && MainView < interop::MainViewCount; ++MainView) {
                if (!MainViewHasInstances[MainView]) {
                    continue;
                }
                const u32 Slot = interop::IndirectViewMain0 + MainView;
                MainPush.CountElementIndex = Slot;
                MainPush.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                MainPush.FilterFlags = MainViewCullFilter(MainView);
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            if (OutlineInstanceCount > 0u) {
                MainPush.CountElementIndex = interop::IndirectViewOutline;
                MainPush.IndirectBaseOffset = interop::IndirectViewOutline * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterOutline;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            if (RunSeeThrough || RunHairDepth) {
                MainPush.CountElementIndex = interop::IndirectViewHairStencil;
                MainPush.IndirectBaseOffset = interop::IndirectViewHairStencil * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterHairStencil;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }
        }
    );
    if (F.RunOcclusionCulling) {
        AddOcclusionCullEarlyPass(F);
    }
}

OcclusionCullPushConstants Renderer::ImplState::UseOcclusionCullBuffers(
    const FrameState& F,
    RenderGraph::PassBuilder& Builder
) {
    OcclusionCullPushConstants Push{};
    Push.ParamsBufferBindless = Occlusion.Params.Bindless[F.RingSlot];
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

    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullEarlyPass",
        [&](RenderGraph::PassBuilder& Builder) {
            OcclusionCullPushConstants Push = UseOcclusionCullBuffers(F, Builder);
            Push.VisibilityBufferBindless = Builder.ReadBuffer(Occlusion.Visibility);
            Push.Phase = 0u;
            return Push;
        },
        [this, GroupCountX](rhi::CommandList& PassCommand, const OcclusionCullPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(GroupCountX, 1, 1);
        }
    );
}

void Renderer::ImplState::AddOcclusionCullLatePasses(FrameState& F) {
    for (u32 Level = 0; Level < Occlusion.LevelCount; ++Level) {
        DepthPyramidBuildPushConstants LevelPush{};
        LevelPush.Mode = (Level == 0u) ? 0u : 1u;
        LevelPush.SourceOffset = (Level == 0u) ? 0u : Occlusion.LevelOffsets[Level - 1u];
        LevelPush.SourceSize = (Level == 0u) ? core::UVec2{std::max(1u, F.ViewW), std::max(1u, F.ViewH)}
                                             : Occlusion.LevelSizes[Level - 1u];
        LevelPush.TargetOffset = Occlusion.LevelOffsets[Level];
        LevelPush.TargetSize = Occlusion.LevelSizes[Level];
        Graph.AddPass(
            "DepthPyramidBuildPass_" + std::to_string(Level),
            [&](RenderGraph::PassBuilder& Builder) {
                DepthPyramidBuildPushConstants Push = LevelPush;
                if (Level == 0u) {
                    Push.SourceDepthBindless = Builder.ReadTexture(*F.PrepassDepth);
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

    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullLatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            OcclusionCullPushConstants Push = UseOcclusionCullBuffers(F, Builder);
            Push.DepthPyramidBufferBindless = Builder.ReadBuffer(Occlusion.DepthPyramid);
            Push.VisibilityBufferBindless = Builder.WriteBuffer(Occlusion.Visibility);
            Push.Phase = 1u;
            return Push;
        },
        [this, GroupCountX](rhi::CommandList& PassCommand, const OcclusionCullPushConstants& Push) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(GroupCountX, 1, 1);
        }
    );

    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    const std::array<bool, interop::MainViewCount> MainViewHasInstances = F.MainViewHasInstances;
    const bool RunSeeThrough = F.RunSeeThrough;
    const PrepassPipelineSet PrepassPipelines = SelectPrepassPipelines(F);
    Graph.AddPass(
        "DepthStencilPrepassLate",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverDepth(*F.PrepassDepth);
            if (F.RunScreenReflections) {
                Builder.WriteOverColor(Targets.PrepassNormalRoughness);
            }
            ReadIndirectDraws(F, Builder);
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags = interop::PassFlagNoSceneDepth;
            return Push;
        },
        [this,
         RingSlot,
         ViewW,
         ViewH,
         PbrInstanceCount,
         IndirectSliceCapacity,
         MainViewHasInstances,
         RunSeeThrough,
         PrepassPipelines](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
            PassCommand.SetSceneViewport(ViewW, ViewH);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());
            const IndirectViewDraws Draws{
                .RingSlot = RingSlot,
                .InstanceCount = PbrInstanceCount,
                .SliceCapacity = IndirectSliceCapacity,
            };
            for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
                if (MainViewHasInstances[MainView]) {
                    const bool DoubleSided = (MainView & interop::MainViewDoubleSidedBit) != 0u;
                    const rhi::GraphicsPipelineHandle Pipeline =
                        DoubleSided ? PrepassPipelines.DoubleSided : PrepassPipelines.SingleSided;
                    DrawIndirectView(PassCommand, Draws, Pipeline, Push, interop::IndirectViewMainLate0 + MainView);
                }
            }
            if (RunSeeThrough) {
                DrawIndirectView(
                    PassCommand,
                    Draws,
                    PrepassPipelines.HairStencil,
                    Push,
                    interop::IndirectViewHairStencil
                );
            }
        }
    );
}

void Renderer::ImplState::AddPrepassAndOcclusionPasses(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    const std::array<bool, interop::MainViewCount> MainViewHasInstances = F.MainViewHasInstances;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    core::Vec2& ScreenJitterNdc = F.ScreenJitterNdc;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    if (RunDepthPrepass || RunOcclusionCulling) {
        F.PrepassDepth = &Targets.PrepassDepth;
        LastStats.DepthPrepassRendered = true;
        const PrepassPipelineSet PrepassPipelines = SelectPrepassPipelines(F);
        Graph.AddPass(
            "DepthStencilPrepass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteClearedDepth(*F.PrepassDepth);
                if (F.RunScreenReflections) {
                    Builder.WriteClearedColor(Targets.PrepassNormalRoughness, core::Vec4{0.0f, 1.0f, 0.0f, 1.0f});
                }
                ReadIndirectDraws(F, Builder);
                PbrPushConstants Push = ReadPbrGeometry(F, Builder);
                Push.PassFlags = interop::PassFlagNoSceneDepth;
                return Push;
            },
            [this,
             RingSlot,
             ViewW,
             ViewH,
             PbrInstanceCount,
             IndirectSliceCapacity,
             MainViewHasInstances,
             RunSeeThrough,
             RunOcclusionCulling,
             PrepassPipelines](rhi::CommandList& PassCommand, const PbrPushConstants& Push) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetSceneViewport(ViewW, ViewH);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

                const IndirectViewDraws Draws{
                    .RingSlot = RingSlot,
                    .InstanceCount = PbrInstanceCount,
                    .SliceCapacity = IndirectSliceCapacity,
                };
                for (u32 MainView = 0; MainView < interop::MainViewCount; ++MainView) {
                    if (MainViewHasInstances[MainView]) {
                        const bool DoubleSided = (MainView & interop::MainViewDoubleSidedBit) != 0u;
                        const rhi::GraphicsPipelineHandle Pipeline =
                            DoubleSided ? PrepassPipelines.DoubleSided : PrepassPipelines.SingleSided;
                        DrawIndirectView(PassCommand, Draws, Pipeline, Push, interop::IndirectViewMain0 + MainView);
                    }
                }
                if (RunSeeThrough && !RunOcclusionCulling) {
                    DrawIndirectView(
                        PassCommand,
                        Draws,
                        PrepassPipelines.HairStencil,
                        Push,
                        interop::IndirectViewHairStencil
                    );
                }
            }
        );
        if (RunOcclusionCulling) {
            AddOcclusionCullLatePasses(F);
        }
    }

    AddToonHairDepthPass(F);

    if (RunScreenOcclusion) {
        const RenderAmbientOcclusionSettings& AoConfig = ActiveScene.PostProcess.AmbientOcclusion;
        const f32 ContactLengthM = ActiveScene.Environment.ContactShadowLengthM;
        LastStats.ScreenOcclusionRendered = true;

        ScreenOcclusionPushConstants Shared{};
        Shared.Flags =
            (AoConfig.Enabled ? ScreenOcclusionFlagAo : 0u) | (ContactLengthM > 0.0f ? ScreenOcclusionFlagContact : 0u);
        Shared.NoiseFrame = (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa)
            ? static_cast<u32>(TemporalFrame() % 64ULL)
            : 0u;
        Shared.InverseResolution =
            core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / static_cast<f32>(std::max(1u, ViewH))};
        Shared.NearPlane = Camera.NearPlane;
        Shared.FarPlane = Camera.FarPlane;
        const ViewShape View = Camera.ComputeViewShape();
        Shared.HalfSlopeX = View.HalfSlope.x;
        Shared.HalfSlopeY = View.HalfSlope.y;
        Shared.HalfOffsetX = View.HalfOffset.x;
        Shared.HalfOffsetY = View.HalfOffset.y;
        Shared.Orthographic = Camera.Orthographic ? 1u : 0u;
        Shared.AoRadiusM = AoConfig.RadiusM;
        Shared.AoFalloffRange = AoConfig.FalloffRangeFraction;
        Shared.AoPower = AoConfig.PowerExponent;
        Shared.AoSliceCount = std::clamp(AoConfig.SliceCount, 1u, 4u);
        Shared.AoStepsPerSlice = std::clamp(AoConfig.StepsPerSlice, 1u, 8u);
        Shared.ContactLengthM = ContactLengthM;
        const core::Vec3 SunView = core::Vec3{Camera.ComputeCameraRelativeView() * core::Vec4{SafeSun, 0.0f}};
        Shared.SunDirectionView = core::Vec4{glm::normalize(core::Vec3{SunView.x, SunView.y, -SunView.z}), 0.0f};
        Shared.JitterNdc = ScreenJitterNdc;
        const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
        Shared.ContactThicknessM = Advanced.ContactShadowThicknessM;
        Shared.ContactThicknessPerM = Advanced.ContactShadowThicknessPerM;
        Shared.ContactStepCount = std::clamp(Advanced.ContactShadowSteps, 1u, 128u);

        Graph.AddPass(
            "ScreenOcclusionPass",
            [&](RenderGraph::PassBuilder& Builder) {
                ScreenOcclusionPushConstants Push = Shared;
                Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
                Builder.WriteOverColor(Targets.ScreenOcclusion[0]);
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ScreenOcclusionPushConstants& Push) {
                PassCommand.SetFullscreenViewport(ViewW, ViewH);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionPipeline);
                PassCommand.PushConstants(Pipelines.ScreenOcclusionPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        Graph.AddPass(
            "ScreenOcclusionDenoisePass",
            [&](RenderGraph::PassBuilder& Builder) {
                ScreenOcclusionPushConstants Push = Shared;
                Push.DepthBindless = Builder.ReadTexture(*F.PrepassDepth);
                Push.SourceBindless = Builder.ReadTexture(Targets.ScreenOcclusion[0]);
                Builder.WriteOverColor(Targets.ScreenOcclusion[1]);
                return Push;
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ScreenOcclusionPushConstants& Push) {
                PassCommand.SetFullscreenViewport(ViewW, ViewH);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionDenoisePipeline);
                PassCommand.PushConstants(Pipelines.ScreenOcclusionDenoisePipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }
}

void Renderer::ImplState::AddToonHairDepthPass(FrameState& F) {
    if (!F.RunHairDepth) {
        return;
    }
    LastStats.HairDepthRendered = true;
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    Graph.AddPass(
        "ToonHairDepthPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedDepth(Targets.ToonHairDepth);
            ReadIndirectDraws(F, Builder);
            PbrPushConstants Push = ReadPbrGeometry(F, Builder);
            Push.PassFlags = interop::PassFlagNoSceneDepth;
            return Push;
        },
        [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity](
            rhi::CommandList& PassCommand,
            const PbrPushConstants& Push
        ) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCommand.SetSceneViewport(ViewW, ViewH);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());

            const IndirectViewDraws Draws{
                .RingSlot = RingSlot,
                .InstanceCount = PbrInstanceCount,
                .SliceCapacity = IndirectSliceCapacity,
            };
            DrawIndirectView(
                PassCommand,
                Draws,
                Pipelines.HairDepthOnlyPipeline,
                Push,
                interop::IndirectViewHairStencil
            );
        }
    );
}

}  // namespace plana::render
