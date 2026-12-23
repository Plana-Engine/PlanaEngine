#include "RendererState.h"

namespace plana::render {

rhi::SamplerHandle Renderer::ImplState::EnsureMaterialSampler(u32 MaxAnisotropy) {
    const u32 Anisotropy = std::clamp(MaxAnisotropy, 1u, static_cast<u32>(MaterialSamplers.size()));
    rhi::SamplerHandle& Sampler = MaterialSamplers[Anisotropy - 1u];
    if (!Sampler.IsValid()) {
        Sampler = RhiDevice.CreateSampler(
            rhi::SamplerDescription{
                .LinearFilter = true,
                .LinearMipFilter = true,
                .AddressClamp = false,
                .MaxAnisotropy = static_cast<f32>(Anisotropy),
                .MaxLod = 16.0f,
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

bool Renderer::ImplState::CreateSkyCubes(const SkyCubeSizes& Sizes) {
    const auto Recreate =
        [this](rhi::TextureHandle& Cube, u32& Bindless, u32 Dimension, u32 MipLevels, const char* Name) {
            if (Cube.IsValid()) {
                RhiDevice.UnregisterBindlessCubemap(Bindless);
                RhiDevice.DestroyTexture(Cube);
            }
            Cube = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = Dimension,
                    .Height = Dimension,
                    .MipLevels = MipLevels,
                    .ArrayLayers = 6,
                    .Dimension = rhi::TextureDimension::TextureCube,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = Name,
                }
            );
            Bindless = Cube.IsValid() ? RhiDevice.RegisterBindlessCubemap(Cube, LinearClampSampler)
                                      : rhi::Device::InvalidBindlessIndex;
            return Cube.IsValid();
        };
    const bool Created =
        Recreate(Ibl.SkyCubeTexture, Ibl.SkyCubeBindless, Sizes.SkyDimension, Sizes.SkyMips, "IblSkyCubemap") &&
        Recreate(
            Ibl.PrefilteredCubeTexture,
            Ibl.PrefilteredCubeBindless,
            Sizes.PrefilterDimension,
            PrefilterCubeMips,
            "IblPrefilteredCubemap"
        );
    Ibl.CubeSizes = Created ? Sizes : SkyCubeSizes{};
    return Created;
}

bool Renderer::ImplState::CreateIblTextures() {
    if (!CreateSkyCubes(GradientSkyCubes(RenderAdvancedSettings{}.SkyGradientCubeResolution))) {
        return false;
    }
    Ibl.IrradianceCubeTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = IrradianceCubeDimension,
            .Height = IrradianceCubeDimension,
            .MipLevels = 1,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblIrradianceCubemap",
        }
    );
    Ibl.BrdfLutTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = BrdfLutDimension,
            .Height = BrdfLutDimension,
            .MipLevels = 1,
            .Dimension = rhi::TextureDimension::Texture2D,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblBrdfLut",
        }
    );
    if (!Ibl.IrradianceCubeTexture.IsValid() || !Ibl.BrdfLutTexture.IsValid()) {
        return false;
    }

    Ibl.IrradianceCubeBindless = RhiDevice.RegisterBindlessCubemap(Ibl.IrradianceCubeTexture, LinearClampSampler);
    Ibl.BrdfLutBindless = RhiDevice.RegisterBindlessTexture(Ibl.BrdfLutTexture, LinearClampSampler);
    return true;
}

bool Renderer::ImplState::CreateFrameRingBuffers() {
    if (!FrameBuffers.ToneCurveRing.Ensure(RhiDevice, sizeof(RenderToneCurveSettings), "ToneCurve")) {
        return false;
    }
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        FrameBuffers.GlobalsBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = sizeof(GpuSceneGlobals),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrSceneGlobalsBuffer",
            }
        );
        const bool DrawCountsCreated = FrameBuffers.DrawCountBuffers[Slot].Create(
            RhiDevice,
            rhi::BufferDescription{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectDrawCounts",
            }
        );
        if (!FrameBuffers.GlobalsBuffers[Slot].IsValid() || !DrawCountsCreated) {
            return false;
        }
        FrameBuffers.GlobalsBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.GlobalsBuffers[Slot]);
    }
    return true;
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
