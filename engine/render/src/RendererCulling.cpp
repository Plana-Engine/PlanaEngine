#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::PrepareOcclusionCulling(FrameState& F) {
    if (!F.RunOcclusionCulling) {
        return;
    }
    OcclusionCullState& State = Occlusion;
    constexpr usize StatsBytes = 2u * sizeof(u32);
    if (State.Stats.Buffers[F.RingSlot].IsValid()) {
        if (const void* Mapped = RhiDevice.MapBuffer(State.Stats.Buffers[F.RingSlot]); Mapped != nullptr) {
            std::array<u32, 2> Counters{};
            std::memcpy(Counters.data(), Mapped, StatsBytes);
            RhiDevice.UnmapBuffer(State.Stats.Buffers[F.RingSlot]);
            State.LastOccluded = Counters[0];
            State.LastLateDrawn = Counters[1];
        }
    }
    const std::array<u32, 2> Zero{};
    if (!State.Stats.Ensure(RhiDevice, StatsBytes, "OcclusionCullStats") ||
        !State.Params.Ensure(RhiDevice, sizeof(GpuOcclusionCullParams), "OcclusionCullParams")) {
        F.RunOcclusionCulling = false;
        return;
    }
    State.Stats.Upload(RhiDevice, F.RingSlot, Zero.data(), StatsBytes);

    if (State.VisibilityCapacity < F.PbrInstanceCount || !State.Visibility.IsValid()) {
        const u32 Capacity = std::max(F.PbrInstanceCount * 2u, 1024u);
        if (!EnsureGpuStorageBuffer(
                State.Visibility,
                State.VisibilityBindless,
                static_cast<usize>(Capacity) * sizeof(u32),
                "OcclusionVisibility"
            )) {
            State.VisibilityCapacity = 0;
            F.RunOcclusionCulling = false;
            return;
        }
        State.VisibilityCapacity = Capacity;
        State.VisibilityNeedsReset = true;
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
    if (State.DepthPyramidCapacityFloats < TotalFloats || !State.DepthPyramid.IsValid()) {
        if (!EnsureGpuStorageBuffer(
                State.DepthPyramid,
                State.DepthPyramidBindless,
                TotalFloats * sizeof(f32),
                "DepthPyramid"
            )) {
            State.DepthPyramidCapacityFloats = 0;
            F.RunOcclusionCulling = false;
            return;
        }
        State.DepthPyramidCapacityFloats = TotalFloats;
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
        FrameBuffers.IndirectBuffers[Draws.RingSlot],
        static_cast<u64>(ViewSlot) * Draws.SliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
        FrameBuffers.DrawCountBuffers[Draws.RingSlot],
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
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;
    bool& GpuCullOn = F.GpuCullOn;

    const bool NeedsZeroIndirect = !RhiDevice.GetProperties().SupportsDrawIndirectCount;
    Graph.AddPass(
        "ResetIndirectCountsPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RenderGraphCounts, rhi::ResourceState::TransferDestination);
            if (NeedsZeroIndirect) {
                Builder.WriteBuffer(RenderGraphIndirect, rhi::ResourceState::TransferDestination);
            }
        },
        [this, RingSlot, NeedsZeroIndirect, PbrInstanceCount](rhi::CommandList& PassCommand) {
            PassCommand.FillBufferU32(
                FrameBuffers.DrawCountBuffers[RingSlot],
                0,
                interop::IndirectViewCount * sizeof(u32),
                0u
            );
            if (NeedsZeroIndirect && PbrInstanceCount > 0u) {
                const u64 IndirectBytes = static_cast<u64>(PbrInstanceCount) * interop::IndirectViewCount *
                    sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.FillBufferU32(FrameBuffers.IndirectBuffers[RingSlot], 0, IndirectBytes, 0u);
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
            Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this,
         RingSlot,
         PbrInstanceCount,
         IndirectSliceCapacity,
         ActiveCascadeCount,
         CascadeMatrices,
         UnjitteredViewProj,
         GpuCullOn,
         MainViewHasInstances,
         OutlineInstanceCount,
         RunSeeThrough,
         RunHairDepth,
         FrameLocalShadowViews,
         ProbeCapture = Probes.Capture,
         RunOcclusionCulling](rhi::CommandList& PassCommand) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCommand.BindComputePipeline(Pipelines.CullPipeline);
            const u32 GroupCountX = (PbrInstanceCount + 63u) / 64u;

            for (u32 Face = 0; ProbeCapture.Active && Face < interop::ProbeFaceViewCount; ++Face) {
                const u32 Slot = interop::IndirectViewProbeFace0 + Face;
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(ProbeCapture.FaceViewProj[Face]);
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = FrameBuffers.IndirectBindless[RingSlot];
                Push.CountBufferBindless = FrameBuffers.DrawCountBindless[RingSlot];
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterStaticOnly;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(CascadeMatrices[CascadeIndex]);
                Push.FrustumPlanes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = FrameBuffers.IndirectBindless[RingSlot];
                Push.CountBufferBindless = FrameBuffers.DrawCountBindless[RingSlot];
                Push.CountElementIndex = CascadeIndex;
                Push.IndirectBaseOffset = CascadeIndex * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            for (u32 TileIndex = 0; TileIndex < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIndex) {
                const u32 Slot = interop::IndirectViewLocalShadow0 + TileIndex;
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(FrameLocalShadowViews[TileIndex].ViewProj);
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = FrameBuffers.IndirectBindless[RingSlot];
                Push.CountBufferBindless = FrameBuffers.DrawCountBindless[RingSlot];
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            CullPushConstants MainPush{};
            MainPush.FrustumPlanes = ExtractFrustumPlanesZo(UnjitteredViewProj);
            MainPush.InstanceCount = PbrInstanceCount;
            MainPush.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
            MainPush.IndirectBufferBindless = FrameBuffers.IndirectBindless[RingSlot];
            MainPush.CountBufferBindless = FrameBuffers.DrawCountBindless[RingSlot];
            MainPush.CullingEnabled = GpuCullOn ? 1u : 0u;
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

void Renderer::ImplState::AddOcclusionCullEarlyPass(FrameState& F) {
    F.RenderGraphOcclusionVisibility =
        Graph.ImportBuffer("OcclusionVisibility", Occlusion.Visibility, rhi::ResourceState::StorageReadWrite);
    F.RenderGraphDepthPyramid =
        Graph.ImportBuffer("DepthPyramid", Occlusion.DepthPyramid, rhi::ResourceState::ShaderRead);
    LastStats.OcclusionCullingRan = true;
    LastStats.OcclusionCulledInstances = Occlusion.LastOccluded;
    LastStats.OcclusionLateInstances = Occlusion.LastLateDrawn;

    if (Occlusion.VisibilityNeedsReset) {
        Occlusion.VisibilityNeedsReset = false;
        const u64 Bytes = static_cast<u64>(Occlusion.VisibilityCapacity) * sizeof(u32);
        Graph.AddPass(
            "OcclusionVisibilityResetPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::TransferDestination);
            },
            [this, Bytes](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(Occlusion.Visibility, 0, Bytes, 1u);
            }
        );
    }

    OcclusionCullPushConstants Push{};
    Push.ParamsBufferBindless = Occlusion.Params.Bindless[F.RingSlot];
    Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[F.RingSlot];
    Push.IndirectBufferBindless = FrameBuffers.IndirectBindless[F.RingSlot];
    Push.CountBufferBindless = FrameBuffers.DrawCountBindless[F.RingSlot];
    Push.VisibilityBufferBindless = Occlusion.VisibilityBindless;
    Push.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
    Push.StatsBufferBindless = Occlusion.Stats.Bindless[F.RingSlot];
    Push.Phase = 0u;
    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullEarlyPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, GroupCountX](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(GroupCountX, 1, 1);
        }
    );
}

void Renderer::ImplState::AddOcclusionCullLatePasses(FrameState& F) {
    for (u32 Level = 0; Level < Occlusion.LevelCount; ++Level) {
        DepthPyramidBuildPushConstants Push{};
        Push.SourceDepthBindless = Targets.PrepassDepthBindless;
        Push.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
        Push.Mode = (Level == 0u) ? 0u : 1u;
        Push.SourceOffset = (Level == 0u) ? 0u : Occlusion.LevelOffsets[Level - 1u];
        Push.SourceSize = (Level == 0u) ? core::UVec2{std::max(1u, F.ViewW), std::max(1u, F.ViewH)}
                                        : Occlusion.LevelSizes[Level - 1u];
        Push.TargetOffset = Occlusion.LevelOffsets[Level];
        Push.TargetSize = Occlusion.LevelSizes[Level];
        Graph.AddPass(
            "DepthPyramidBuildPass_" + std::to_string(Level),
            [&](RenderGraph::PassBuilder& Builder) {
                if (Level == 0u) {
                    Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                }
                Builder.WriteBuffer(F.RenderGraphDepthPyramid, rhi::ResourceState::StorageReadWrite);
            },
            [this, Push](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.DepthPyramidBuildPipeline);
                PassCommand.PushComputeConstants(Pipelines.DepthPyramidBuildPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((Push.TargetSize[0] + 7u) / 8u, (Push.TargetSize[1] + 7u) / 8u, 1);
            }
        );
    }

    OcclusionCullPushConstants CullPush{};
    CullPush.ParamsBufferBindless = Occlusion.Params.Bindless[F.RingSlot];
    CullPush.InstanceBufferBindless = FrameBuffers.InstanceBindless[F.RingSlot];
    CullPush.IndirectBufferBindless = FrameBuffers.IndirectBindless[F.RingSlot];
    CullPush.CountBufferBindless = FrameBuffers.DrawCountBindless[F.RingSlot];
    CullPush.VisibilityBufferBindless = Occlusion.VisibilityBindless;
    CullPush.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
    CullPush.StatsBufferBindless = Occlusion.Stats.Bindless[F.RingSlot];
    CullPush.Phase = 1u;
    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullLatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphDepthPyramid, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this, CullPush, GroupCountX](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &CullPush, sizeof(CullPush), 0);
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
            Builder.WriteDepth(F.RenderGraphPrepassDepth, false, 1.0f);
            if (F.RenderGraphPrepassNormalRoughness.IsValid()) {
                Builder.WriteColor(F.RenderGraphPrepassNormalRoughness, false);
            }
            DeclarePbrGeometryReads(F, Builder);
            Builder.ReadBuffer(F.RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(F.RenderGraphCounts, rhi::ResourceState::IndirectArgument);
        },
        [this,
         RingSlot,
         ViewW,
         ViewH,
         PbrInstanceCount,
         IndirectSliceCapacity,
         MainViewHasInstances,
         RunSeeThrough,
         PrepassPipelines](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
            PbrPushConstants Push{};
            Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
            Push.PassFlags = interop::PassFlagNoSceneDepth;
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
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    if (RunDepthPrepass || RunOcclusionCulling) {
        RenderGraphPrepassDepth =
            Graph.ImportTexture("DepthStencilPrepass", Targets.PrepassDepth, Targets.PrepassDepthState);
        if (F.RunScreenReflections) {
            F.RenderGraphPrepassNormalRoughness = Graph.ImportTexture(
                "PrepassNormalRoughness",
                Targets.PrepassNormalRoughness,
                Targets.PrepassNormalRoughnessState
            );
        }
        LastStats.DepthPrepassRendered = true;
        const PrepassPipelineSet PrepassPipelines = SelectPrepassPipelines(F);
        Graph.AddPass(
            "DepthStencilPrepass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepth(RenderGraphPrepassDepth, true, 1.0f);
                if (F.RenderGraphPrepassNormalRoughness.IsValid()) {
                    Builder.WriteColor(F.RenderGraphPrepassNormalRoughness, true, core::Vec4{0.0f, 1.0f, 0.0f, 1.0f});
                }
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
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
             PrepassPipelines](rhi::CommandList& PassCommand) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.PassFlags = interop::PassFlagNoSceneDepth;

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
        for (u32 Index = 0; Index < 2u; ++Index) {
            RenderGraphScreenOcclusion[Index] = Graph.ImportTexture(
                (Index == 0u) ? "ScreenOcclusionRaw" : "ScreenOcclusion",
                Targets.ScreenOcclusion[Index],
                Targets.ScreenOcclusionStates[Index]
            );
        }
        LastStats.ScreenOcclusionRendered = true;

        ScreenOcclusionPushConstants OcclusionPush{};
        OcclusionPush.DepthBindless = Targets.PrepassDepthBindless;
        OcclusionPush.SourceBindless = Targets.ScreenOcclusionBindless[0];
        OcclusionPush.Flags =
            (AoConfig.Enabled ? ScreenOcclusionFlagAo : 0u) | (ContactLengthM > 0.0f ? ScreenOcclusionFlagContact : 0u);
        OcclusionPush.NoiseFrame = (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa)
            ? static_cast<u32>(TemporalFrame() % 64ULL)
            : 0u;
        OcclusionPush.InverseResolution =
            core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / static_cast<f32>(std::max(1u, ViewH))};
        OcclusionPush.NearPlane = Camera.NearPlane;
        OcclusionPush.FarPlane = Camera.FarPlane;
        const ViewShape View = Camera.ComputeViewShape();
        OcclusionPush.HalfSlopeX = View.HalfSlope.x;
        OcclusionPush.HalfSlopeY = View.HalfSlope.y;
        OcclusionPush.HalfOffsetX = View.HalfOffset.x;
        OcclusionPush.HalfOffsetY = View.HalfOffset.y;
        OcclusionPush.Orthographic = Camera.Orthographic ? 1u : 0u;
        OcclusionPush.AoRadiusM = AoConfig.RadiusM;
        OcclusionPush.AoFalloffRange = AoConfig.FalloffRangeFraction;
        OcclusionPush.AoPower = AoConfig.PowerExponent;
        OcclusionPush.AoSliceCount = std::clamp(AoConfig.SliceCount, 1u, 4u);
        OcclusionPush.AoStepsPerSlice = std::clamp(AoConfig.StepsPerSlice, 1u, 8u);
        OcclusionPush.ContactLengthM = ContactLengthM;
        const core::Vec3 SunView = core::Vec3{Camera.ComputeCameraRelativeView() * core::Vec4{SafeSun, 0.0f}};
        OcclusionPush.SunDirectionView = core::Vec4{glm::normalize(core::Vec3{SunView.x, SunView.y, -SunView.z}), 0.0f};
        OcclusionPush.JitterNdc = ScreenJitterNdc;
        const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
        OcclusionPush.ContactThicknessM = Advanced.ContactShadowThicknessM;
        OcclusionPush.ContactThicknessPerM = Advanced.ContactShadowThicknessPerM;
        OcclusionPush.ContactStepCount = std::clamp(Advanced.ContactShadowSteps, 1u, 128u);

        const RenderGraphTextureHandle RenderGraphOcclusionRaw = RenderGraphScreenOcclusion[0];
        const RenderGraphTextureHandle RenderGraphOcclusion = RenderGraphScreenOcclusion[1];
        Graph.AddPass(
            "ScreenOcclusionPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphOcclusionRaw, false);
            },
            [this, ViewW, ViewH, OcclusionPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionPipeline);
                PassCommand.PushConstants(Pipelines.ScreenOcclusionPipeline, &OcclusionPush, sizeof(OcclusionPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        Graph.AddPass(
            "ScreenOcclusionDenoisePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphOcclusionRaw, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphOcclusion, false);
            },
            [this, ViewW, ViewH, OcclusionPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionDenoisePipeline);
                PassCommand
                    .PushConstants(Pipelines.ScreenOcclusionDenoisePipeline, &OcclusionPush, sizeof(OcclusionPush), 0);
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
    F.RenderGraphToonHairDepth =
        Graph.ImportTexture("ToonHairDepth", Targets.ToonHairDepth, Targets.ToonHairDepthState);
    LastStats.HairDepthRendered = true;
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    Graph.AddPass(
        "ToonHairDepthPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepth(F.RenderGraphToonHairDepth, true, 1.0f);
            DeclarePbrGeometryReads(F, Builder);
            Builder.ReadBuffer(F.RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(F.RenderGraphCounts, rhi::ResourceState::IndirectArgument);
        },
        [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity](rhi::CommandList& PassCommand) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            PbrPushConstants Push{};
            Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
            Push.PassFlags = interop::PassFlagNoSceneDepth;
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
