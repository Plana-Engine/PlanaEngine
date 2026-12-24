#include "RendererState.h"

namespace plana::render {

rhi::SamplerHandle Renderer::ImplState::EnsureMaterialSampler(u32 MaxAnisotropy, AntiAliasingMode AntiAliasing) {
    // Temporal anti-aliasing averages many jittered samples of a pixel, so it can take them from a mip a level finer.
    const bool IsTemporal = AntiAliasing == AntiAliasingMode::Taa;
    auto& Samplers = IsTemporal ? TemporalMaterialSamplers : MaterialSamplers;
    const u32 Anisotropy = std::clamp(MaxAnisotropy, 1u, static_cast<u32>(Samplers.size()));
    rhi::SamplerHandle& Sampler = Samplers[Anisotropy - 1u];
    if (!Sampler.IsValid()) {
        Sampler = RhiDevice.CreateSampler(
            rhi::SamplerDescription{
                .LinearFilter = true,
                .LinearMipFilter = true,
                .AddressClamp = false,
                .MaxAnisotropy = static_cast<f32>(Anisotropy),
                .MaxLod = 16.0f,
                .MipLodBias = IsTemporal ? -1.0f : 0.0f,
                .DebugName = "MaterialAnisotropySampler",
            }
        );
    }
    return Sampler;
}

void Renderer::ImplState::CreateSharedSamplers() {
    LinearClampSampler = RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 16.0f,
            .DebugName = "LinearClampSampler",
        }
    );
    NearestClampSampler = RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 1.0f,
            .DebugName = "NearestClampSampler",
        }
    );
    ShadowCompareSampler = RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .AddressBorderWhite = true,
            .MaxLod = 1.0f,
            .CompareEnable = true,
            .Compare = rhi::CompareOp::LessOrEqual,
            .DebugName = "CsmPcfCompareSampler",
        }
    );
}

bool Renderer::ImplState::CreateInitialGpuResources(core::UVec2 TargetSize) {
    const rhi::SamplerHandle MaterialSampler = EnsureMaterialSampler(
        RenderPostProcessSettings{}.TextureMaxAnisotropy,
        RenderPostProcessSettings{}.AntiAliasing
    );
    return RecreateRenderTargets(TargetSize.x, TargetSize.y) && EnsureShadowMapArray(Shadows.ShadowMapResolution) &&
        AssetCache.Initialize(RhiDevice, MaterialSampler) && CreateIblTextures() && CreateDrawCountBuffers() &&
        CreateAutoExposureBuffers() && EnsureInstanceAndIndirectCapacity(InitialMaxInstances);
}

bool Renderer::ImplState::CreateDrawCountBuffers() {
    return std::ranges::all_of(FrameBuffers.DrawCountBuffers, [this](GraphBuffer& DrawCounts) {
        return DrawCounts.Create(
            RhiDevice,
            rhi::BufferDescription{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectDrawCounts",
            }
        );
    });
}

bool Renderer::ImplState::CreateAutoExposureBuffers() {
    const std::array<u32, 256> ZeroBins{};
    const std::array<f32, 4> InitialExposure = {1.0f, 1.0f, 0.0f, 0.0f};
    constexpr usize GridBytes = LocalExposureGridCells * sizeof(core::Vec2);
    return EnsureStorageBuffer(AutoExposure.LuminanceHistogramBuffer, sizeof(ZeroBins), "LuminanceHistogramBuffer") &&
        EnsureStorageBuffer(AutoExposure.ExposureStateBuffer, sizeof(InitialExposure), "AutoExposureStateBuffer") &&
        EnsureStorageBuffer(AutoExposure.LuminanceGridBuffer, GridBytes, "LuminanceGridBuffer") &&
        EnsureStorageBuffer(AutoExposure.ExposureOffsetGridBuffer, GridBytes, "ExposureOffsetGridBuffer") &&
        AutoExposure.LuminanceHistogramBuffer.Upload(RhiDevice, ZeroBins.data(), sizeof(ZeroBins)) &&
        AutoExposure.ExposureStateBuffer.Upload(RhiDevice, InitialExposure.data(), sizeof(InitialExposure));
}

core::Result<void> Renderer::ImplState::LoadShadersAndPipelines() {
    if (core::Result<void> Loaded = PipelineRecipes.LoadShaders(RhiDevice, ShaderFiles, Shaders); !Loaded) {
        return core::Fail(std::move(Loaded).error().WithContext("shaders"));
    }
    return PipelineRecipes.CreatePipelines(RhiDevice, Shaders, Pipelines);
}

}  // namespace plana::render
