#include "RendererState.h"

namespace plana::render {

namespace {

rhi::TextureDescription ScreenTargetDescription(u32 Width, u32 Height, rhi::Format Format, const char* DebugName) {
    return rhi::TextureDescription{
        .Width = Width,
        .Height = Height,
        .PixelFormat = Format,
        .Usage = rhi::TextureUsage::Sampled |
            (rhi::IsDepthFormat(Format) ? rhi::TextureUsage::DepthStencilAttachment
                                        : rhi::TextureUsage::ColorAttachment),
        .DebugName = DebugName,
    };
}

rhi::TextureDescription CopyableColorTargetDescription(u32 Width, u32 Height, const char* DebugName) {
    rhi::TextureDescription Description = ScreenTargetDescription(Width, Height, rhi::Format::RGBA8Unorm, DebugName);
    Description.Usage = Description.Usage | rhi::TextureUsage::TransferSource;
    return Description;
}

}  // namespace

bool Renderer::ImplState::EnsureInstanceCapacity(usize NeededInstances) {
    const usize Required = std::max<usize>(NeededInstances, 1u);
    if (Required <= FrameBuffers.InstanceCapacity) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureInstanceCapacity::Grow");

    const usize NewCap = std::max<usize>(Required * 2ULL, InitialMaxInstances);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (!FrameBuffers.InstanceBuffers[Slot].Create(
                RhiDevice,
                rhi::BufferDescription{
                    .SizeBytes = NewCap * sizeof(GpuInstanceData),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "PbrInstanceBuffer",
                }
            )) {
            return false;
        }
    }

    FrameBuffers.InstanceCapacity = NewCap;
    return true;
}

bool Renderer::ImplState::EnsureIndirectCapacity(usize NeededInstances, usize NeededViews) {
    const auto Ensure = [&](GraphBuffer& Buffer, usize SizeBytes, const char* DebugName) {
        return SizeBytes <= Buffer.GetSizeBytes() ||
            Buffer.Create(
                RhiDevice,
                rhi::BufferDescription{
                    .SizeBytes = SizeBytes * 2u,
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect |
                        rhi::BufferUsage::StagingDestination | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::GpuOnly,
                    .DebugName = DebugName,
                }
            );
    };
    const usize CommandBytes =
        std::max<usize>(NeededInstances, 1u) * NeededViews * sizeof(rhi::DrawIndexedIndirectCommand);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (!Ensure(FrameBuffers.IndirectBuffers[Slot], CommandBytes, "PbrIndirectCommandBuffer") ||
            !Ensure(FrameBuffers.DrawCountBuffers[Slot], NeededViews * sizeof(u32), "PbrIndirectDrawCounts")) {
            return false;
        }
    }
    return true;
}

bool Renderer::ImplState::RecreateViewportTargets(u32 NewViewW, u32 NewViewH) {
    NewViewW = std::max(1u, NewViewW);
    NewViewH = std::max(1u, NewViewH);
    if (Targets.HdrSceneColor.IsValid() && ViewportWidth == NewViewW && ViewportHeight == NewViewH) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::RecreateViewportTargets");
    RhiDevice.WaitIdle();
    DestroyScreenReflectionTargets();
    DestroyBloomChain(Targets.BloomChain);
    DestroyBloomChain(Targets.DiffusionChain);
    Targets.TaaHistoryValid = false;
    CameraHistory.HasPreviousCamera = false;

    bool AllCreated = Targets.ViewportColor.Create(
        RhiDevice,
        CopyableColorTargetDescription(NewViewW, NewViewH, "ViewportColorTarget"),
        LinearClampSampler
    );
    const auto Create =
        [&](GraphTexture& Target, rhi::Format Format, rhi::SamplerHandle Sampler, const char* DebugName) {
            AllCreated &=
                Target.Create(RhiDevice, ScreenTargetDescription(NewViewW, NewViewH, Format, DebugName), Sampler);
        };
    Create(Targets.ViewportDepth, rhi::Format::D32Float, NearestClampSampler, "ViewportDepthTarget");
    Create(Targets.PrepassDepth, rhi::Format::D32FloatS8Uint, NearestClampSampler, "DepthStencilPrepassTarget");
    Create(Targets.ToonHairDepth, rhi::Format::D32Float, NearestClampSampler, "ToonHairDepthTarget");
    Create(Targets.ToonFaceDepth, rhi::Format::D32Float, NearestClampSampler, "ToonFaceDepthTarget");
    Create(
        Targets.PrepassNormalRoughness,
        PrepassNormalRoughnessFormat,
        NearestClampSampler,
        "PrepassNormalRoughnessTarget"
    );
    Create(Targets.ReflectionDepth, rhi::Format::D32Float, NearestClampSampler, "ReflectionDepthTarget");
    Create(Targets.ScreenOcclusion[0], rhi::Format::RG16Float, NearestClampSampler, "ScreenOcclusionRawTarget");
    Create(Targets.ScreenOcclusion[1], rhi::Format::RG16Float, NearestClampSampler, "ScreenOcclusionTarget");
    Create(Targets.TracedSunVisibility, rhi::Format::RG8Unorm, NearestClampSampler, "TracedSunVisibilityTarget");
    Create(Targets.SunVisibility, rhi::Format::R8Unorm, NearestClampSampler, "SunVisibilityTarget");
    for (GraphTexture& Traced : Targets.TracedPanelVisibility) {
        Create(Traced, rhi::Format::RGBA8Unorm, NearestClampSampler, "TracedPanelVisibilityTarget");
    }
    for (GraphTexture& Filtered : Targets.PanelVisibility) {
        Create(Filtered, rhi::Format::RGBA8Unorm, NearestClampSampler, "PanelVisibilityTarget");
    }
    Create(Targets.GiLookup, rhi::Format::RGBA16Float, NearestClampSampler, "GiLookupTarget");
    Create(Targets.DofColor, rhi::Format::RGBA16Float, LinearClampSampler, "BokehDofColorTarget");
    Create(Targets.MotionBlurColor, rhi::Format::RGBA16Float, LinearClampSampler, "MotionBlurColorTarget");
    Create(Targets.HdrSceneColor, rhi::Format::RGBA16Float, LinearClampSampler, "HdrSceneColorTarget");
    Create(Targets.Velocity, rhi::Format::RG16Float, LinearClampSampler, "VelocityBufferTarget");
    Create(Targets.LdrPostTemporary, rhi::Format::RGBA8Unorm, LinearClampSampler, "LdrToneMappedTemporary");
    Create(Targets.SelectionMask, rhi::Format::R8Unorm, LinearClampSampler, "SelectionMaskTarget");
    Create(Targets.ParticleReactive, rhi::Format::R8Unorm, LinearClampSampler, "ParticleReactiveTarget");
    Create(
        Targets.ParticleRefractionShift,
        rhi::Format::RG16Float,
        LinearClampSampler,
        "ParticleRefractionShiftTarget"
    );
    Create(Targets.RefractedHdrColor, rhi::Format::RGBA16Float, LinearClampSampler, "RefractedHdrColorTarget");
    Create(Targets.TaaHistory[0], rhi::Format::RGBA16Float, LinearClampSampler, "TaaHistoryA");
    Create(Targets.TaaHistory[1], rhi::Format::RGBA16Float, LinearClampSampler, "TaaHistoryB");
    CreateBloomChain(Targets.BloomChain, "Bloom", NewViewW, NewViewH);

    ViewportWidth = NewViewW;
    ViewportHeight = NewViewH;
    return AllCreated;
}

bool Renderer::ImplState::RecreateRenderTargets(u32 NewWidth, u32 NewHeight) {
    if (NewWidth == 0 || NewHeight == 0) {
        return false;
    }
    if (Targets.SceneColor.IsValid() && TargetWidth == NewWidth && TargetHeight == NewHeight) {
        return true;
    }

    RhiDevice.WaitIdle();
    const bool SceneColorCreated = Targets.SceneColor.Create(
        RhiDevice,
        CopyableColorTargetDescription(NewWidth, NewHeight, "SceneColorTarget"),
        LinearClampSampler
    );
    const bool SceneDepthCreated = Targets.SceneDepth.Create(
        RhiDevice,
        ScreenTargetDescription(NewWidth, NewHeight, rhi::Format::D32Float, "SceneDepthTarget"),
        NearestClampSampler
    );

    const u64 ReadbackBytes = static_cast<u64>(NewWidth) * static_cast<u64>(NewHeight) * 4ULL;
    const bool ReadbackCreated = Targets.ReadbackBuffer.Create(
        RhiDevice,
        rhi::BufferDescription{
            .SizeBytes = ReadbackBytes,
            .Usage = rhi::BufferUsage::StagingDestination,
            .Memory = rhi::MemoryUsage::GpuToCpu,
            .DebugName = "SceneReadbackBuffer",
        }
    );

    TargetWidth = NewWidth;
    TargetHeight = NewHeight;

    const u32 DesiredViewW =
        (ViewportCompositionMode && RequestedViewportWidth > 0) ? RequestedViewportWidth : NewWidth;
    const u32 DesiredViewH =
        (ViewportCompositionMode && RequestedViewportHeight > 0) ? RequestedViewportHeight : NewHeight;
    if (!RecreateViewportTargets(DesiredViewW, DesiredViewH)) {
        return false;
    }

    return SceneColorCreated && SceneDepthCreated && ReadbackCreated;
}

bool Renderer::ImplState::EnsureStorageBuffer(
    GraphBuffer& Buffer,
    usize SizeBytes,
    const char* Name,
    rhi::MemoryUsage Memory
) {
    if (Buffer.GetSizeBytes() >= SizeBytes) {
        return true;
    }
    return Buffer.Create(
        RhiDevice,
        rhi::BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = Memory,
            .DebugName = Name,
        }
    );
}

bool Renderer::ImplState::ClearStatsBuffer(GraphBuffer& Buffer, usize WordCount, const char* Name) {
    const std::vector<u32> Zeros(std::bit_ceil(std::max<usize>(WordCount, 1024u)), 0u);
    const usize SizeBytes = Zeros.size() * sizeof(u32);
    return EnsureStorageBuffer(Buffer, SizeBytes, Name, rhi::MemoryUsage::CpuToGpu) &&
        Buffer.Upload(RhiDevice, Zeros.data(), SizeBytes);
}

}  // namespace plana::render
