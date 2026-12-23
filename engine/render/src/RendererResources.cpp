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

bool Renderer::ImplState::ReplaceLutTexture(
    rhi::TextureHandle& Texture,
    u32& BindlessSlot,
    u32 Width,
    u32 Height,
    const std::vector<u8>& PixelsRgba8,
    const char* DebugName
) {
    if (PixelsRgba8.size() != static_cast<usize>(Width) * Height * 4ULL || Width == 0u || Height == 0u) {
        return false;
    }
    const rhi::TextureHandle NewTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = Width,
            .Height = Height,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = DebugName,
        }
    );
    if (!NewTexture.IsValid() ||
        !RhiDevice
             .UploadTextureData(NewTexture, PixelsRgba8.data(), PixelsRgba8.size(), rhi::ResourceState::ShaderRead)) {
        if (NewTexture.IsValid()) {
            RhiDevice.DestroyTexture(NewTexture);
        }
        return false;
    }
    if (BindlessSlot == rhi::Device::InvalidBindlessIndex) {
        BindlessSlot = RhiDevice.RegisterBindlessTexture(NewTexture, LinearClampSampler);
    } else {
        RhiDevice.UpdateBindlessTexture(BindlessSlot, NewTexture, LinearClampSampler);
    }
    if (Texture.IsValid()) {
        RhiDevice.DestroyTexture(Texture);
    }
    Texture = NewTexture;
    return BindlessSlot != rhi::Device::InvalidBindlessIndex;
}

void Renderer::ImplState::UpdateToonRampAtlas(const RenderToonSettings& Toon) {
    const core::Vec3 CoolTint = glm::max(Toon.Shading.ShadowCoolTint, core::Vec3{0.0f, 0.0f, 0.0f});
    const f32 CoolBlend = std::clamp(Toon.Shading.ShadowCoolBlend, 0.0f, 1.0f);
    if (LookTextures.ToonRampAtlasTexture.IsValid() && LookTextures.BakedToonRampRows == Toon.RampRows &&
        LookTextures.BakedToonCoolTint == CoolTint && LookTextures.BakedToonCoolBlend == CoolBlend) {
        return;
    }
    const auto SmoothStep = [](f32 Edge0, f32 Edge1, f32 Value) {
        const f32 Range = std::max(Edge1 - Edge0, 1e-5f);
        const f32 T = std::clamp((Value - Edge0) / Range, 0.0f, 1.0f);
        return T * T * (3.0f - 2.0f * T);
    };
    const auto ToByte = [](f32 Value) {
        return static_cast<u8>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f));
    };
    std::vector<u8> Pixels(static_cast<usize>(ToonRampAtlasWidth) * ToonRampAtlasHeight * 4ULL, 255u);
    for (u32 Row = 0; Row < ToonRampRowCount; ++Row) {
        const RenderToonRampRow& RampRow = Toon.RampRows[Row];
        const f32 Soft = std::max(RampRow.ShadowSoftnessRatio, 1e-3f);
        const f32 DeepSoft = std::max(RampRow.DeepShadowSoftnessRatio, 1e-3f);
        const core::Vec3 ShadowTint = glm::mix(RampRow.ShadowTint, RampRow.ShadowTint * CoolTint, CoolBlend);
        const core::Vec3 DeepShadowTint =
            glm::mix(RampRow.DeepShadowTint, RampRow.DeepShadowTint * CoolTint, CoolBlend);
        for (u32 Px = 0; Px < ToonRampAtlasWidth; ++Px) {
            const f32 U = (static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonRampAtlasWidth);
            const f32 Lit = SmoothStep(RampRow.ShadowThresholdRatio - Soft, RampRow.ShadowThresholdRatio + Soft, U);
            const f32 Deep =
                SmoothStep(RampRow.DeepShadowThresholdRatio - DeepSoft, RampRow.DeepShadowThresholdRatio + DeepSoft, U);
            const core::Vec3 PrimaryTint = glm::mix(ShadowTint, core::Vec3{1.0f, 1.0f, 1.0f}, Lit);
            const core::Vec3 ShadowBandTint = glm::mix(DeepShadowTint, ShadowTint, Deep);

            const usize PrimaryBase = (static_cast<usize>(Row) * ToonRampAtlasWidth + Px) * 4ULL;
            Pixels[PrimaryBase + 0] = ToByte(PrimaryTint.x);
            Pixels[PrimaryBase + 1] = ToByte(PrimaryTint.y);
            Pixels[PrimaryBase + 2] = ToByte(PrimaryTint.z);
            Pixels[PrimaryBase + 3] = ToByte(Lit);

            const usize SecondaryBase = (static_cast<usize>(Row + ToonRampRowCount) * ToonRampAtlasWidth + Px) * 4ULL;
            Pixels[SecondaryBase + 0] = ToByte(ShadowBandTint.x);
            Pixels[SecondaryBase + 1] = ToByte(ShadowBandTint.y);
            Pixels[SecondaryBase + 2] = ToByte(ShadowBandTint.z);
            Pixels[SecondaryBase + 3] = ToByte(Deep);
        }
    }
    if (ReplaceLutTexture(
            LookTextures.ToonRampAtlasTexture,
            LookTextures.ToonRampAtlasBindless,
            ToonRampAtlasWidth,
            ToonRampAtlasHeight,
            Pixels,
            "ToonRampLutAtlas"
        )) {
        LookTextures.BakedToonRampRows = Toon.RampRows;
        LookTextures.BakedToonCoolTint = CoolTint;
        LookTextures.BakedToonCoolBlend = CoolBlend;
        ++LookTextures.ToonRampBakeCount;
    }
}

void Renderer::ImplState::EnsureToonMatCap() {
    if (LookTextures.ToonMatCapTexture.IsValid()) {
        return;
    }
    const core::Vec3 KeyLight = glm::normalize(core::Vec3{-0.45f, 0.55f, 0.70f});
    std::vector<u8> Pixels(static_cast<usize>(ToonMatCapDimension) * ToonMatCapDimension * 4ULL, 255u);
    for (u32 Py = 0; Py < ToonMatCapDimension; ++Py) {
        for (u32 Px = 0; Px < ToonMatCapDimension; ++Px) {
            const f32 Nx = ((static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f - 1.0f;
            const f32 Ny = 1.0f - ((static_cast<f32>(Py) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f;
            const f32 RadiusSquared = std::min(Nx * Nx + Ny * Ny, 1.0f);
            const core::Vec3 Normal{Nx, Ny, std::sqrt(1.0f - RadiusSquared)};
            const f32 Diffuse = std::max(glm::dot(Normal, KeyLight), 0.0f);
            const core::Vec3 Reflected = glm::reflect(core::Axis::Forward, Normal);
            const f32 Highlight = std::pow(std::max(glm::dot(Reflected, KeyLight), 0.0f), 24.0f);
            const f32 Fresnel = std::pow(1.0f - Normal.z, 3.0f);
            const f32 Value = std::clamp(0.16f + 0.34f * Diffuse + 0.55f * Highlight + 0.22f * Fresnel, 0.0f, 1.0f);
            const auto Byte = static_cast<u8>(std::lround(Value * 255.0f));
            const usize Base = (static_cast<usize>(Py) * ToonMatCapDimension + Px) * 4ULL;
            Pixels[Base + 0] = Byte;
            Pixels[Base + 1] = Byte;
            Pixels[Base + 2] = Byte;
        }
    }
    if (!ReplaceLutTexture(
            LookTextures.ToonMatCapTexture,
            LookTextures.ToonMatCapBindless,
            ToonMatCapDimension,
            ToonMatCapDimension,
            Pixels,
            "ToonProceduralMatCap"
        )) {
        PLANA_LOG_ERROR("the toon matcap texture was not created");
    }
}

void Renderer::ImplState::EnsureTonyLut() {
    if (LookTextures.TonyLutAttempted) {
        return;
    }
    LookTextures.TonyLutAttempted = true;
    const std::vector<u8> Bytes = ShaderFiles.ReadDataFile(TonyMcMapfaceLutFileName);
    const core::Result<DecodedLut3D> Decoded = DecodeRgb9e5DdsLut(Bytes);
    std::string Error;
    if (Bytes.empty()) {
        Error = "file not found";
    } else if (!Decoded) {
        Error = Decoded.error().Message;
    } else {
        const DecodedLut3D& Lut = *Decoded;
        const std::vector<u16> Strip = BuildLutStripRgba16F(Lut);
        const rhi::TextureHandle NewTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Lut.Size * Lut.Size,
                .Height = Lut.Size,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = "TonyMcMapfaceLutStrip",
            }
        );
        if (NewTexture.IsValid() &&
            RhiDevice.UploadTextureData(
                NewTexture,
                Strip.data(),
                Strip.size() * sizeof(u16),
                rhi::ResourceState::ShaderRead
            )) {
            LookTextures.TonyLutTexture = NewTexture;
            LookTextures.TonyLutBindless = RhiDevice.RegisterBindlessTexture(NewTexture, LinearClampSampler);
            return;
        }
        if (NewTexture.IsValid()) {
            RhiDevice.DestroyTexture(NewTexture);
        }
        Error = "GPU upload failed";
    }
    PLANA_LOG_WARN(
        "Tony McMapface LUT '{}' unavailable ({}); TonyMcMapface falls back to Neutral",
        TonyMcMapfaceLutFileName,
        Error
    );
}

bool Renderer::ImplState::EnsureAreaLightTable() {
    if (LookTextures.AreaLightTableTexture.IsValid()) {
        return true;
    }
    constexpr u32 TableSize = 64;
    constexpr usize HeaderBytes = 148;
    constexpr usize TexelBytes = static_cast<usize>(TableSize) * 3u * TableSize * sizeof(u16) * 4u;
    const std::vector<u8> Bytes = ShaderFiles.ReadDataFile("AreaLightGgx.dds");
    if (Bytes.size() != HeaderBytes + TexelBytes) {
        PLANA_LOG_ERROR("AreaLightGgx.dds is missing or not the table fit_area_light_table.py writes");
        return false;
    }
    const rhi::TextureHandle Texture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = TableSize * 3u,
            .Height = TableSize,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "AreaLightTable",
        }
    );
    if (!Texture.IsValid() ||
        !RhiDevice.UploadTextureData(Texture, Bytes.data() + HeaderBytes, TexelBytes, rhi::ResourceState::ShaderRead)) {
        return false;
    }
    LookTextures.AreaLightTableTexture = Texture;
    LookTextures.AreaLightTableBindless = RhiDevice.RegisterBindlessTexture(Texture, LinearClampSampler);
    return true;
}

void Renderer::ImplState::UpdateColorLut(const RenderColorGradingSettings& Grading) {
    const bool HasLut = Grading.Enabled && Grading.LutSize >= 2u && Grading.LutStripRgba8 != nullptr &&
        Grading.LutStripRgba8->size() == static_cast<usize>(Grading.LutSize) * Grading.LutSize * Grading.LutSize * 4ULL;
    if (!HasLut) {
        LookTextures.UploadedLutSize = 0;
        return;
    }
    if (LookTextures.ColorLutTexture.IsValid() && LookTextures.UploadedLutRevision == Grading.LutRevision &&
        LookTextures.UploadedLutSize == Grading.LutSize) {
        return;
    }
    if (ReplaceLutTexture(
            LookTextures.ColorLutTexture,
            LookTextures.ColorLutBindless,
            Grading.LutSize * Grading.LutSize,
            Grading.LutSize,
            *Grading.LutStripRgba8,
            "ColorGradingLutStrip"
        )) {
        LookTextures.UploadedLutRevision = Grading.LutRevision;
        LookTextures.UploadedLutSize = Grading.LutSize;
    } else {
        LookTextures.UploadedLutSize = 0;
    }
}

bool Renderer::ImplState::EnsureDebugLineBufferCapacity(usize NeededVertices) {
    if (NeededVertices <= Overlay.DebugLineVertexCapacity && Overlay.DebugLineBuffers[0].IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureDebugLineBufferCapacity::Grow");

    const usize NewCap = std::max<usize>(NeededVertices * 2ULL, InitialMaxDebugLineVertices);
    for (rhi::BufferHandle& Buffer : Overlay.DebugLineBuffers) {
        if (Buffer.IsValid()) {
            RhiDevice.DestroyBuffer(Buffer);
            Buffer = {};
        }
        Buffer = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewCap * sizeof(DebugLineGpuVertex),
                .Usage = rhi::BufferUsage::Vertex,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "DebugLineDynamicVB",
            }
        );
        if (!Buffer.IsValid()) {
            return false;
        }
    }
    Overlay.DebugLineVertexCapacity = NewCap;
    return true;
}

bool Renderer::ImplState::EnsureOverlayBufferCapacity(usize NeededVertices, usize NeededIndices) {
    if (NeededVertices <= Overlay.OverlayVertexCapacity && NeededIndices <= Overlay.OverlayIndexCapacity &&
        Overlay.OverlayVertexBuffers[0].IsValid() && Overlay.OverlayIndexBuffers[0].IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureOverlayBufferCapacity::Grow");

    const usize NewVertexCap = std::max<usize>(NeededVertices * 2ULL, InitialOverlayVertices);
    const usize NewIndexCap = std::max<usize>(NeededIndices * 2ULL, InitialOverlayIndices);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (Overlay.OverlayVertexBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(Overlay.OverlayVertexBuffers[Slot]);
        }
        if (Overlay.OverlayIndexBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(Overlay.OverlayIndexBuffers[Slot]);
        }
        Overlay.OverlayVertexBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewVertexCap * sizeof(core::UiVertex),
                .Usage = rhi::BufferUsage::Vertex,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "OverlayDynamicVB",
            }
        );
        Overlay.OverlayIndexBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewIndexCap * sizeof(u32),
                .Usage = rhi::BufferUsage::Index,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "OverlayDynamicIB",
            }
        );
        if (!Overlay.OverlayVertexBuffers[Slot].IsValid() || !Overlay.OverlayIndexBuffers[Slot].IsValid()) {
            return false;
        }
    }
    Overlay.OverlayVertexCapacity = NewVertexCap;
    Overlay.OverlayIndexCapacity = NewIndexCap;
    return true;
}

bool Renderer::ImplState::EnsureInstanceAndIndirectCapacity(usize NeededInstances) {
    const usize Required = std::max<usize>(NeededInstances, 1u);
    if (Required <= FrameBuffers.InstanceCapacity && FrameBuffers.InstanceBuffers[0].IsValid() &&
        FrameBuffers.IndirectBuffers[0].IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureInstanceAndIndirectCapacity::Grow");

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
            ) ||
            !FrameBuffers.IndirectBuffers[Slot].Create(
                RhiDevice,
                rhi::BufferDescription{
                    .SizeBytes = NewCap * interop::IndirectViewCount * sizeof(rhi::DrawIndexedIndirectCommand),
                    .Usage =
                        rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::GpuOnly,
                    .DebugName = "PbrIndirectCommandBuffer",
                }
            )) {
            return false;
        }
    }

    FrameBuffers.InstanceCapacity = NewCap;
    return true;
}

bool Renderer::ImplState::EnsureBonePaletteCapacity(usize NeededMatrices) {
    const usize Required = std::max<usize>(NeededMatrices, 64u);
    if (Required <= FrameBuffers.BonePaletteCapacity && FrameBuffers.BonePaletteBuffers[0].IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureBonePaletteCapacity::Grow");
    const usize NewCap = std::max<usize>(Required * 2ULL, 512ULL);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (FrameBuffers.BonePaletteBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessStorageBuffer(FrameBuffers.BonePaletteBindless[Slot]);
            FrameBuffers.BonePaletteBindless[Slot] = rhi::Device::InvalidBindlessIndex;
        }
        if (FrameBuffers.BonePaletteBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(FrameBuffers.BonePaletteBuffers[Slot]);
        }
        FrameBuffers.BonePaletteBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewCap * sizeof(core::Mat4),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrBonePaletteBuffer",
            }
        );
        if (!FrameBuffers.BonePaletteBuffers[Slot].IsValid()) {
            return false;
        }
        FrameBuffers.BonePaletteBindless[Slot] =
            RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.BonePaletteBuffers[Slot]);
    }
    FrameBuffers.BonePaletteCapacity = NewCap;
    return true;
}

bool Renderer::ImplState::EnsureActiveMorphCapacity(usize NeededChannels) {
    const usize Required = std::max<usize>(NeededChannels, 64u);
    if (Required <= FrameBuffers.ActiveMorphCapacity && FrameBuffers.ActiveMorphBuffers[0].IsValid()) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::EnsureActiveMorphCapacity::Grow");
    const usize NewCap = std::max<usize>(Required * 2ULL, 256ULL);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (FrameBuffers.ActiveMorphBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessStorageBuffer(FrameBuffers.ActiveMorphBindless[Slot]);
            FrameBuffers.ActiveMorphBindless[Slot] = rhi::Device::InvalidBindlessIndex;
        }
        if (FrameBuffers.ActiveMorphBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(FrameBuffers.ActiveMorphBuffers[Slot]);
        }
        FrameBuffers.ActiveMorphBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewCap * sizeof(GpuActiveMorphChannel),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrActiveMorphBuffer",
            }
        );
        if (!FrameBuffers.ActiveMorphBuffers[Slot].IsValid()) {
            return false;
        }
        FrameBuffers.ActiveMorphBindless[Slot] =
            RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.ActiveMorphBuffers[Slot]);
    }
    FrameBuffers.ActiveMorphCapacity = NewCap;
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
    Create(
        Targets.PrepassNormalRoughness,
        PrepassNormalRoughnessFormat,
        NearestClampSampler,
        "PrepassNormalRoughnessTarget"
    );
    Create(Targets.ReflectionDepth, rhi::Format::D32Float, NearestClampSampler, "ReflectionDepthTarget");
    Create(Targets.GiLookup, rhi::Format::RGBA16Float, NearestClampSampler, "GiLookupTarget");
    Create(Targets.ScreenOcclusion[0], rhi::Format::RG16Float, NearestClampSampler, "ScreenOcclusionRawTarget");
    Create(Targets.ScreenOcclusion[1], rhi::Format::RG16Float, NearestClampSampler, "ScreenOcclusionTarget");
    Create(Targets.TracedSunVisibility, rhi::Format::RG8Unorm, NearestClampSampler, "TracedSunVisibilityTarget");
    Create(Targets.SunVisibility, rhi::Format::R8Unorm, NearestClampSampler, "SunVisibilityTarget");
    Create(Targets.TracedPanelVisibility[0], rhi::Format::RGBA8Unorm, NearestClampSampler, "TracedPanelDiffuseTarget");
    Create(Targets.TracedPanelVisibility[1], rhi::Format::RGBA8Unorm, NearestClampSampler, "TracedPanelSpecularTarget");
    Create(Targets.PanelVisibility[0], rhi::Format::RGBA8Unorm, NearestClampSampler, "PanelDiffuseTarget");
    Create(Targets.PanelVisibility[1], rhi::Format::RGBA8Unorm, NearestClampSampler, "PanelSpecularTarget");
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
