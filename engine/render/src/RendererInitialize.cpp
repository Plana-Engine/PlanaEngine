#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::CreateSharedSamplers() {
    MaterialAnisotropySampler = RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = false,
            .MaxAnisotropy = 8.0f,
            .MaxLod = 16.0f,
            .DebugName = "MaterialAnisotropySampler",
        }
    );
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

bool Renderer::ImplState::CreateIblTextures() {
    Ibl.SkyCubeTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = SkyCubeDimension,
            .Height = SkyCubeDimension,
            .MipLevels = SkyCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblSkyCubemap",
        }
    );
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
    Ibl.PrefilteredCubeTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = PrefilterCubeDimension,
            .Height = PrefilterCubeDimension,
            .MipLevels = PrefilterCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblPrefilteredCubemap",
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
    if (!Ibl.SkyCubeTexture.IsValid() || !Ibl.IrradianceCubeTexture.IsValid() ||
        !Ibl.PrefilteredCubeTexture.IsValid() || !Ibl.BrdfLutTexture.IsValid()) {
        return false;
    }

    Ibl.SkyCubeBindless = RhiDevice.RegisterBindlessCubemap(Ibl.SkyCubeTexture, LinearClampSampler);
    Ibl.IrradianceCubeBindless = RhiDevice.RegisterBindlessCubemap(Ibl.IrradianceCubeTexture, LinearClampSampler);
    Ibl.PrefilteredCubeBindless = RhiDevice.RegisterBindlessCubemap(Ibl.PrefilteredCubeTexture, LinearClampSampler);
    Ibl.BrdfLutBindless = RhiDevice.RegisterBindlessTexture(Ibl.BrdfLutTexture, LinearClampSampler);
    return true;
}

bool Renderer::ImplState::CreateFrameRingBuffers() {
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
    if (!AutoExposure.LuminanceHistogramBuffer.IsValid() || !AutoExposure.ExposureStateBuffer.IsValid()) {
        return false;
    }

    const std::vector<u32> ZeroBins(256, 0u);
    const std::array<f32, 4> InitialExposure = {1.0f, 1.0f, 0.0f, 0.0f};
    (void)RhiDevice
        .UploadBufferData(AutoExposure.LuminanceHistogramBuffer, ZeroBins.data(), ZeroBins.size() * sizeof(u32));
    (void)RhiDevice.UploadBufferData(AutoExposure.ExposureStateBuffer, InitialExposure.data(), sizeof(InitialExposure));
    AutoExposure.HistogramBindless = RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.LuminanceHistogramBuffer);
    AutoExposure.ExposureBindless = RhiDevice.RegisterBindlessStorageBuffer(AutoExposure.ExposureStateBuffer);
    return true;
}

bool Renderer::ImplState::CompileShadersAndPipelines(const std::string& ShaderSearchDirectory) {
    const std::filesystem::path ShaderDirectory = ResolveShaderDirectory(ShaderSearchDirectory);
    if (ShaderDirectory.empty()) {
        PLANA_LOG_ERROR(Render, "Could not locate Slang shader directory (PbrCommon.slang)");
        return false;
    }
    ShaderEnvironment =
        ShaderCompileEnvironment{.ShaderDirectory = ShaderDirectory, .SearchPaths = {ShaderDirectory.string()}};
    if (!PipelineRecipes.CompileShaders(RhiDevice, Compiler, ShaderEnvironment, Shaders)) {
        return false;
    }
    return PipelineRecipes.CreatePipelines(RhiDevice, Shaders, Pipelines);
}

}  // namespace plana::render
