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
        FrameBuffers.DrawCountBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectDrawCounts",
            }
        );
        if (!FrameBuffers.GlobalsBuffers[Slot].IsValid() || !FrameBuffers.DrawCountBuffers[Slot].IsValid()) {
            return false;
        }
        FrameBuffers.GlobalsBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.GlobalsBuffers[Slot]);
        FrameBuffers.DrawCountBindless[Slot] =
            RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.DrawCountBuffers[Slot]);
    }
    return true;
}

bool Renderer::ImplState::CreateAutoExposureBuffers() {
    AutoExposure.LuminanceHistogramBuffer = RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 256 * sizeof(u32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "LuminanceHistogramBuffer",
        }
    );
    AutoExposure.ExposureStateBuffer = RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 4 * sizeof(f32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "AutoExposureStateBuffer",
        }
    );
    const auto CreateExposureGrid = [&](const char* DebugName) {
        return RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = LocalExposureGridCells * sizeof(core::Vec2),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = DebugName,
            }
        );
    };
    AutoExposure.LuminanceGridBuffer = CreateExposureGrid("LuminanceGridBuffer");
    AutoExposure.ExposureOffsetGridBuffer = CreateExposureGrid("ExposureOffsetGridBuffer");
    if (!AutoExposure.LuminanceHistogramBuffer.IsValid() || !AutoExposure.ExposureStateBuffer.IsValid() ||
        !AutoExposure.LuminanceGridBuffer.IsValid() || !AutoExposure.ExposureOffsetGridBuffer.IsValid()) {
        return false;
    }

    const std::vector<u32> ZeroBins(256, 0u);
    const std::array<f32, 4> InitialExposure = {1.0f, 1.0f, 0.0f, 0.0f};
    if (!RhiDevice
             .UploadBufferData(AutoExposure.LuminanceHistogramBuffer, ZeroBins.data(), ZeroBins.size() * sizeof(u32)) ||
        !RhiDevice
             .UploadBufferData(AutoExposure.ExposureStateBuffer, InitialExposure.data(), sizeof(InitialExposure))) {
        return false;
    }
    AutoExposure.HistogramBindless = RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.LuminanceHistogramBuffer);
    AutoExposure.ExposureBindless = RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.ExposureStateBuffer);
    AutoExposure.LuminanceGridBindless = RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.LuminanceGridBuffer);
    AutoExposure.ExposureOffsetGridBindless =
        RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.ExposureOffsetGridBuffer);
    return true;
}

core::Result<void> Renderer::ImplState::LoadShadersAndPipelines() {
    if (core::Result<void> Loaded = PipelineRecipes.LoadShaders(RhiDevice, ShaderFiles, Shaders); !Loaded) {
        return core::Fail(std::move(Loaded).error().WithContext("shaders"));
    }
    return PipelineRecipes.CreatePipelines(RhiDevice, Shaders, Pipelines);
}

}  // namespace plana::render
