#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    const bool DrawWireframe = ActiveScene.PostProcess.VisualizationMode == interop::VisualizationModeWireframe &&
        Pipelines.PbrWireframePipeline.IsValid();

    // Pass 7: HDR Opaque PBR + Skybox Pass (MRT: HdrSceneColor + VelocityBuffer + Depth)
    Graph.AddPass(
        "HdrPbrAndSkyboxPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphHdrColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
            Builder.WriteColor(RenderGraphVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteDepth(RenderGraphViewportDepth, true, 1.0f);
            if (RenderGraphPrepassDepth.IsValid()) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphScreenOcclusion[1].IsValid()) {
                Builder.ReadTexture(RenderGraphScreenOcclusion[1], rhi::ResourceState::ShaderRead);
            }
            if (F.RenderGraphScreenReflection[1].IsValid()) {
                Builder.ReadTexture(F.RenderGraphScreenReflection[1], rhi::ResourceState::ShaderRead);
            }
            Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            // A probe captured this frame is sampled here.
            if (F.RenderGraphProbeIrradiance.IsValid()) {
                Builder.ReadTexture(F.RenderGraphProbeIrradiance, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(F.RenderGraphProbePrefiltered, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
        },
        [this,
         RingSlot,
         ViewW,
         ViewH,
         PbrInstanceCount,
         IndirectSliceCapacity,
         HasDoubleSidedInstances,
         RunOcclusionCulling,
         DrawWireframe](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);

            if (PbrInstanceCount > 0u) {
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants PbrPush{};
                PbrPush.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
                PbrPush.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                PbrPush.ExplicitInstanceIndex = 0;
                PbrPush.UseExplicitInstance = 0;

                PassCommand.BindGraphicsPipeline(Pipelines.PbrSingleSidedPipeline);
                PassCommand.PushConstants(Pipelines.PbrSingleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                const u64 SingleOffset = static_cast<u64>(interop::IndirectViewMainSingleSided) *
                    IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.DrawIndexedIndirectCount(
                    FrameBuffers.IndirectBuffers[RingSlot],
                    SingleOffset,
                    FrameBuffers.DrawCountBuffers[RingSlot],
                    interop::IndirectViewMainSingleSided * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;

                if (HasDoubleSidedInstances) {
                    PassCommand.BindGraphicsPipeline(Pipelines.PbrDoubleSidedPipeline);
                    PassCommand.PushConstants(Pipelines.PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u64 DoubleOffset = static_cast<u64>(interop::IndirectViewMainDoubleSided) *
                        IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        FrameBuffers.IndirectBuffers[RingSlot],
                        DoubleOffset,
                        FrameBuffers.DrawCountBuffers[RingSlot],
                        interop::IndirectViewMainDoubleSided * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }

                // Instances the late occlusion phase found newly visible.
                const auto DrawLate = [&](rhi::GraphicsPipelineHandle Pipeline, u32 ViewSlot) {
                    PassCommand.BindGraphicsPipeline(Pipeline);
                    PassCommand.PushConstants(Pipeline, &PbrPush, sizeof(PbrPush), 0);
                    PassCommand.DrawIndexedIndirectCount(
                        FrameBuffers.IndirectBuffers[RingSlot],
                        static_cast<u64>(ViewSlot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
                        FrameBuffers.DrawCountBuffers[RingSlot],
                        ViewSlot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                };
                if (RunOcclusionCulling) {
                    DrawLate(Pipelines.PbrSingleSidedPipeline, interop::IndirectViewMainLateSingleSided);
                    if (HasDoubleSidedInstances) {
                        DrawLate(Pipelines.PbrDoubleSidedPipeline, interop::IndirectViewMainLateDoubleSided);
                    }
                }
                if (DrawWireframe) {
                    DrawWireframeOverlay(
                        PassCommand,
                        PbrPush,
                        RingSlot,
                        PbrInstanceCount,
                        IndirectSliceCapacity,
                        RunOcclusionCulling
                    );
                }
            }

            // Skybox background at depth == 1.0 (unflipped fullscreen triangle)
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
            SkyboxPushConstants SkyPush{};
            SkyPush.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            PassCommand.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

// Wireframe visualization mode: the triangle edges of every opaque instance (both cull slices) on top of the dark
// surfaces the opaque draws just wrote.
void Renderer::ImplState::DrawWireframeOverlay(
    rhi::CommandList& PassCommand,
    PbrPushConstants Push,
    u32 RingSlot,
    u32 PbrInstanceCount,
    u32 IndirectSliceCapacity,
    bool IncludeOcclusionLateViews
) {
    Push.PassFlags = interop::PassFlagWireframe;
    PassCommand.BindGraphicsPipeline(Pipelines.PbrWireframePipeline);
    PassCommand.PushConstants(Pipelines.PbrWireframePipeline, &Push, sizeof(Push), 0);
    const u32 ViewCount = IncludeOcclusionLateViews ? 4u : 2u;
    const std::array<u32, 4> Views{
        interop::IndirectViewMainSingleSided,
        interop::IndirectViewMainDoubleSided,
        interop::IndirectViewMainLateSingleSided,
        interop::IndirectViewMainLateDoubleSided,
    };
    for (u32 ViewIndex = 0u; ViewIndex < ViewCount; ++ViewIndex) {
        const u32 View = Views[ViewIndex];
        PassCommand.DrawIndexedIndirectCount(
            FrameBuffers.IndirectBuffers[RingSlot],
            static_cast<u64>(View) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
            FrameBuffers.DrawCountBuffers[RingSlot],
            View * sizeof(u32),
            PbrInstanceCount
        );
        ++LastStats.DrawCalls;
        LastStats.IndirectDrawMaxCount += PbrInstanceCount;
    }
}

void Renderer::ImplState::AddOutlineAndSeeThroughPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 7a (Optional): CharacterOutlinePass (inverted hull over the opaque Toon surfaces)
    if (OutlineInstanceCount > 0u) {
        LastStats.OutlineInstances = OutlineInstanceCount;
        Graph.AddPass(
            "CharacterOutlinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.WriteColor(RenderGraphVelocity, false);
                Builder.WriteDepth(RenderGraphViewportDepth, false);
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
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
                PassCommand.BindGraphicsPipeline(Pipelines.CharacterOutlinePipeline);
                PassCommand.PushConstants(Pipelines.CharacterOutlinePipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexedIndirectCount(
                    FrameBuffers.IndirectBuffers[RingSlot],
                    static_cast<u64>(interop::IndirectViewOutline) * IndirectSliceCapacity *
                        sizeof(rhi::DrawIndexedIndirectCommand),
                    FrameBuffers.DrawCountBuffers[RingSlot],
                    interop::IndirectViewOutline * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    // Pass 7c (Optional): Toon eye / eyebrow see-through over bangs. The prepass target is bound
    // as the (read-only in practice) depth/stencil attachment: depth test off, stencil ==
    // StencilRefHair, so only pixels whose front-most opaque surface is hair receive the blend.
    if (RunSeeThrough) {
        LastStats.SeeThroughDraws = static_cast<u32>(SeeThroughDraws.size());
        const f32 SeeThroughOpacity = std::clamp(ToonConfig.Shading.SeeThroughOpacity, 0.0f, 1.0f);
        Graph.AddPass(
            "ToonSeeThroughPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.WriteDepth(RenderGraphPrepassDepth, false);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                DeclarePbrGeometryReads(F, Builder);
            },
            [this, RingSlot, ViewW, ViewH, SeeThroughDraws, SeeThroughOpacity](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
                Push.UseExplicitInstance = 1u;
                Push.PassFlags = interop::PassFlagSeeThrough | interop::PassFlagNoSceneDepth |
                    interop::PassFlagNoScreenSpaceTextures;
                Push.PassAlphaScale = SeeThroughOpacity;

                bool BoundDoubleSided = false;
                bool HasBoundPipeline = false;
                for (const TransparentDrawItem& Item : SeeThroughDraws) {
                    const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                        ? Pipelines.SeeThroughDoubleSidedPipeline
                        : Pipelines.SeeThroughSingleSidedPipeline;
                    if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                        PassCommand.BindGraphicsPipeline(DesiredPipe);
                        HasBoundPipeline = true;
                        BoundDoubleSided = Item.DoubleSided;
                    }
                    Push.ExplicitInstanceIndex = Item.InstanceIndex;
                    PassCommand.PushConstants(DesiredPipe, &Push, sizeof(Push), 0);
                    PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                    ++LastStats.DrawCalls;
                }
            }
        );
    }
}

void Renderer::ImplState::OrderTransparentRuns(FrameState& F) {
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    std::vector<TransparentOrderItem> Items;
    Items.reserve(F.TransparentDraws.size() + Emitters.size());
    for (usize Index = 0; Index < F.TransparentDraws.size(); ++Index) {
        const TransparentDrawItem& Draw = F.TransparentDraws[Index];
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = 0,
                .CameraDistanceSquared = Draw.CameraDepthSquared,
                .TieKey = Draw.TieKey,
                .ParticleEmitter = false,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    for (usize Index = 0; Index < Emitters.size(); ++Index) {
        const core::Vec3 Offset = Emitters[Index].Origin.ToCameraRelative(F.Camera.WorldOrigin);
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = Emitters[Index].SortPriority,
                .CameraDistanceSquared = glm::dot(Offset, Offset),
                .TieKey = Emitters[Index].Key,
                .ParticleEmitter = true,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    F.TransparentRuns = render::OrderTransparentRuns(Items);
    ParticleGpuState& State = Particles;
    State.EmitterRuns.assign(Emitters.size(), 0u);
    u32 Run = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (!Step.ParticleEmitters) {
            continue;
        }
        for (const u32 Emitter : Step.Indices) {
            State.EmitterRuns[Emitter] = Run;
        }
        ++Run;
    }
    State.RunSlotCounts.assign(Run, 0u);
}

void Renderer::ImplState::AddTransparentAndParticlePasses(FrameState& F) {
    LastStats.Particles = 0;
    LastStats.ParticleEmitters = 0;
    ParticleGpuState& State = Particles;
    const u32 DepthBindless = ViewportCompositionMode ? Targets.ViewportDepthBindless : Targets.SceneDepthBindless;
    const bool DrawParticles = State.FrameEmitterCount > 0u && DepthBindless != rhi::Device::InvalidBindlessIndex;
    if (State.FrameEmitterCount > 0u) {
        AddParticleSimulatePass(F);
        LastStats.Particles = State.FrameSlotCount;
        LastStats.ParticleEmitters = State.FrameEmitterCount;
    }

    // Pass 7e: the transparent surfaces and the particle sprites over the lit, fogged scene, back to front by runs.
    // Each fogs itself at its own depth (ray-marched spot beams are not in front of them).
    u32 ParticleRun = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (Step.ParticleEmitters) {
            if (DrawParticles) {
                AddParticleDrawPass(F, ParticleRun, ParticleRun == 0u);
            }
            ++ParticleRun;
            continue;
        }
        std::vector<TransparentDrawItem> Draws;
        Draws.reserve(Step.Indices.size());
        for (const u32 Index : Step.Indices) {
            Draws.push_back(F.TransparentDraws[Index]);
        }
        AddTransparentSurfacePass(F, Draws);
    }
    if (DrawParticles) {
        State.DrawBufferState = rhi::ResourceState::ShaderRead;
        State.SortKeyBufferState = rhi::ResourceState::ShaderRead;
    }
}

// Sorted back-to-front AlphaMode::Blend surfaces: one color attachment (the HDR color) and the depth for testing
// only, so the velocity buffer is untouched.
void Renderer::ImplState::AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws) {
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    Graph.AddPass(
        "HdrTransparentPbrPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(F.RenderGraphHdrColor, false);
            Builder.WriteDepth(F.RenderGraphViewportDepth, false);
            if (F.RenderGraphPrepassDepth.IsValid()) {
                Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphBones, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
        },
        [this, RingSlot, ViewW, ViewH, Draws](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            bool BoundDoubleSided = false;
            bool HasBoundPipeline = false;

            PbrPushConstants PbrPush{};
            PbrPush.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            PbrPush.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
            PbrPush.UseExplicitInstance = 1u;
            PbrPush.PassFlags = interop::PassFlagNoScreenSpaceTextures | interop::PassFlagApplyFog;

            for (const TransparentDrawItem& Item : Draws) {
                const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                    ? Pipelines.PbrTransparentDoubleSidedPipeline
                    : Pipelines.PbrTransparentSingleSidedPipeline;
                if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                    PassCommand.BindGraphicsPipeline(DesiredPipe);
                    HasBoundPipeline = true;
                    BoundDoubleSided = Item.DoubleSided;
                }
                PbrPush.ExplicitInstanceIndex = Item.InstanceIndex;
                PassCommand.PushConstants(DesiredPipe, &PbrPush, sizeof(PbrPush), 0);
                PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                ++LastStats.DrawCalls;
            }
        }
    );
}

}  // namespace plana::render
