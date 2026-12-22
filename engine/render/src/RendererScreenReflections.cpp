#include "RendererState.h"

namespace plana::render {

PrepassPipelineSet Renderer::ImplState::SelectPrepassPipelines(const FrameState& F) const {
    if (F.RunScreenReflections) {
        return PrepassPipelineSet{
            .SingleSided = Pipelines.PrepassNormalRoughnessSingleSidedPipeline,
            .DoubleSided = Pipelines.PrepassNormalRoughnessDoubleSidedPipeline,
            .HairStencil = Pipelines.PrepassNormalRoughnessHairStencilPipeline,
        };
    }
    return PrepassPipelineSet{
        .SingleSided = Pipelines.PrepassSingleSidedPipeline,
        .DoubleSided = Pipelines.PrepassDoubleSidedPipeline,
        .HairStencil = Pipelines.PrepassHairStencilPipeline,
    };
}

bool Renderer::ImplState::EnsureScreenReflectionTargets(u32 Width, u32 Height) {
    Width = std::max(1u, Width);
    Height = std::max(1u, Height);
    if (Targets.ScreenReflectionWidth == Width && Targets.ScreenReflectionHeight == Height &&
        Targets.ScreenReflectionBindless[0] != rhi::Device::InvalidBindlessIndex &&
        Targets.ScreenReflectionBindless[1] != rhi::Device::InvalidBindlessIndex) {
        return true;
    }
    DestroyScreenReflectionTargets();
    for (u32 Index = 0; Index < 2u; ++Index) {
        Targets.ScreenReflection[Index] = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Width,
                .Height = Height,
                .PixelFormat = ScreenReflectionFormat,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = (Index == 0u) ? "ScreenReflectionRawTarget" : "ScreenReflectionTarget",
            }
        );
        if (!Targets.ScreenReflection[Index].IsValid()) {
            DestroyScreenReflectionTargets();
            return false;
        }
        Targets.ScreenReflectionBindless[Index] =
            RhiDevice.RegisterBindlessTexture(Targets.ScreenReflection[Index], LinearClampSampler);
    }
    Targets.ScreenReflectionWidth = Width;
    Targets.ScreenReflectionHeight = Height;
    return true;
}

void Renderer::ImplState::DestroyScreenReflectionTargets() {
    for (u32 Index = 0; Index < 2u; ++Index) {
        UnregisterAndDestroyTexture(Targets.ScreenReflection[Index], Targets.ScreenReflectionBindless[Index]);
        Targets.ScreenReflectionStates[Index] = rhi::ResourceState::Undefined;
    }
    Targets.ScreenReflectionWidth = 0;
    Targets.ScreenReflectionHeight = 0;
}

void Renderer::ImplState::AddScreenReflectionPasses(FrameState& F) {
    if (!F.RunScreenReflections) {
        return;
    }
    const RenderScreenReflectionSettings& ReflectionConfig = ActiveScene.PostProcess.ScreenReflections;
    const ScreenReflectionTraceShape Shape = ScreenReflectionTraceShapeFor(ReflectionConfig.Quality);
    const u32 OutputW = Targets.ScreenReflectionWidth;
    const u32 OutputH = Targets.ScreenReflectionHeight;
    const CameraData& Camera = F.Camera;

    const u32 PreviousIndex = 1u - static_cast<u32>(RenderedFrames % 2ULL);
    F.RenderGraphTaaPrevious = Graph.ImportTexture(
        "TaaHistoryPrevious",
        Targets.TaaHistory[PreviousIndex],
        Targets.TaaHistoryStates[PreviousIndex]
    );
    for (u32 Index = 0; Index < 2u; ++Index) {
        F.RenderGraphScreenReflection[Index] = Graph.ImportTexture(
            (Index == 0u) ? "ScreenReflectionRaw" : "ScreenReflection",
            Targets.ScreenReflection[Index],
            Targets.ScreenReflectionStates[Index]
        );
    }
    LastStats.ScreenReflectionsRendered = true;

    ScreenReflectionPushConstants Push{};
    Push.GlobalsBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Push.DepthBindless = Targets.PrepassDepthBindless;
    Push.NormalRoughnessBindless = Targets.PrepassNormalRoughnessBindless;
    Push.HistoryBindless = Targets.TaaHistoryBindless[PreviousIndex];
    Push.SourceBindless = Targets.ScreenReflectionBindless[0];
    Push.StepCount = Shape.StepCount;
    Push.NoiseFrame = static_cast<u32>(TemporalFrame() % 64ULL);
    Push.MaxRoughness = std::clamp(ReflectionConfig.MaxRoughness, 0.0f, 1.0f);
    Push.DepthInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, F.ViewW)), 1.0f / static_cast<f32>(std::max(1u, F.ViewH))};
    Push.OutputInverseResolution =
        core::Vec2{1.0f / static_cast<f32>(std::max(1u, OutputW)), 1.0f / static_cast<f32>(std::max(1u, OutputH))};
    Push.NearPlane = Camera.NearPlane;
    Push.FarPlane = Camera.FarPlane;
    const ViewShape View = Camera.ComputeViewShape();
    Push.HalfSlopeX = View.HalfSlope.x;
    Push.HalfSlopeY = View.HalfSlope.y;
    Push.HalfOffsetX = View.HalfOffset.x;
    Push.HalfOffsetY = View.HalfOffset.y;
    Push.Orthographic = Camera.Orthographic ? 1u : 0u;
    Push.MaxDistanceM = std::max(ReflectionConfig.MaxDistanceM, 0.0f);
    Push.ThicknessM = std::max(ReflectionConfig.ThicknessM, 0.0f);
    Push.JitterNdc = F.ScreenJitterNdc;
    Push.CameraOriginDelta = core::Vec4{
        static_cast<f32>(Camera.WorldOrigin.X - CameraHistory.PreviousCameraOrigin.X),
        static_cast<f32>(Camera.WorldOrigin.Y - CameraHistory.PreviousCameraOrigin.Y),
        static_cast<f32>(Camera.WorldOrigin.Z - CameraHistory.PreviousCameraOrigin.Z),
        0.0f,
    };
    const RenderAdvancedSettings& Advanced = ActiveScene.PostProcess.Advanced;
    Push.RefineStepCount = std::min(Advanced.ScreenReflectionRefineSteps, 16u);
    Push.ScreenEdgeFade = std::max(Advanced.ScreenReflectionEdgeFadeFraction, 0.001f);
    Push.ThicknessPerM = Advanced.ScreenReflectionThicknessPerM;

    Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[F.RingSlot];
    const rhi::GraphicsPipelineHandle TracePipeline =
        ProbeGi.Active ? Pipelines.ScreenReflectionTraceWithRaysPipeline : Pipelines.ScreenReflectionTracePipeline;

    const RenderGraphTextureHandle RenderGraphRaw = F.RenderGraphScreenReflection[0];
    const RenderGraphTextureHandle RenderGraphResolved = F.RenderGraphScreenReflection[1];
    const RenderGraphTextureHandle RenderGraphHistory = F.RenderGraphTaaPrevious;
    Graph.AddPass(
        "ScreenReflectionTracePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphPrepassNormalRoughness, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(RenderGraphHistory, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            if (ProbeGi.Active) {
                Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(F.RenderGraphGiVolumes, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(F.RenderGraphGiProbeStates, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(F.RenderGraphGiIrradianceAtlas, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(F.RenderGraphGiDistanceAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.WriteColor(RenderGraphRaw, false);
        },
        [this, OutputW, OutputH, Push, TracePipeline](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(OutputW, OutputH, false);
            PassCommand.BindGraphicsPipeline(TracePipeline);
            PassCommand.PushConstants(TracePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    Graph.AddPass(
        "ScreenReflectionResolvePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphPrepassNormalRoughness, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(RenderGraphRaw, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RenderGraphResolved, false);
        },
        [this, OutputW, OutputH, Push](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(OutputW, OutputH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ScreenReflectionResolvePipeline);
            PassCommand.PushConstants(Pipelines.ScreenReflectionResolvePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

}  // namespace plana::render
