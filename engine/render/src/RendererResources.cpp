#include "RendererState.h"

namespace plana::render {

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
    // Rows [0, 8): primary shade band (RGB = ShadowTint -> White, A = primary lit weight).
    // Rows [8, 16): secondary core-shadow band (RGB = DeepShadowTint -> ShadowTint, A = deep->primary weight),
    // sampled independently of bangs hair shadow so bangs trigger primary shade without crushing core shadow.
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
            const core::Vec3 Reflected = glm::reflect(core::Vec3{0.0f, 0.0f, -1.0f}, Normal);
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
    (void)ReplaceLutTexture(
        LookTextures.ToonMatCapTexture,
        LookTextures.ToonMatCapBindless,
        ToonMatCapDimension,
        ToonMatCapDimension,
        Pixels,
        "ToonProceduralMatCap"
    );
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

    if (Overlay.DebugLineBuffers[0].IsValid()) {
        RhiDevice.WaitIdle();
    }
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

    if (Overlay.OverlayVertexBuffers[0].IsValid() || Overlay.OverlayIndexBuffers[0].IsValid()) {
        RhiDevice.WaitIdle();
    }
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

    if (FrameBuffers.InstanceBuffers[0].IsValid() || FrameBuffers.IndirectBuffers[0].IsValid()) {
        RhiDevice.WaitIdle();
    }
    const usize NewCap = std::max<usize>(Required * 2ULL, InitialMaxInstances);
    for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
        if (FrameBuffers.InstanceBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessStorageBuffer(FrameBuffers.InstanceBindless[Slot]);
            FrameBuffers.InstanceBindless[Slot] = rhi::Device::InvalidBindlessIndex;
        }
        if (FrameBuffers.IndirectBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessStorageBuffer(FrameBuffers.IndirectBindless[Slot]);
            FrameBuffers.IndirectBindless[Slot] = rhi::Device::InvalidBindlessIndex;
        }
        if (FrameBuffers.InstanceBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(FrameBuffers.InstanceBuffers[Slot]);
        }
        if (FrameBuffers.IndirectBuffers[Slot].IsValid()) {
            RhiDevice.DestroyBuffer(FrameBuffers.IndirectBuffers[Slot]);
        }

        FrameBuffers.InstanceBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewCap * sizeof(GpuInstanceData),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrInstanceBuffer",
            }
        );
        FrameBuffers.IndirectBuffers[Slot] = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = NewCap * interop::IndirectViewCount * sizeof(rhi::DrawIndexedIndirectCommand),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectCommandBuffer",
            }
        );
        if (!FrameBuffers.InstanceBuffers[Slot].IsValid() || !FrameBuffers.IndirectBuffers[Slot].IsValid()) {
            return false;
        }

        FrameBuffers.InstanceBindless[Slot] =
            RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.InstanceBuffers[Slot]);
        FrameBuffers.IndirectBindless[Slot] =
            RhiDevice.RegisterBindlessStorageBuffer(FrameBuffers.IndirectBuffers[Slot]);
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
    if (FrameBuffers.BonePaletteBuffers[0].IsValid()) {
        RhiDevice.WaitIdle();
    }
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
    if (FrameBuffers.ActiveMorphBuffers[0].IsValid()) {
        RhiDevice.WaitIdle();
    }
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

void Renderer::ImplState::DestroyViewportTargets() {
    if (Targets.ViewportColor.IsValid() || Targets.HdrSceneColor.IsValid()) {
        RhiDevice.WaitIdle();
    }
    if (Targets.ViewportColor.IsValid()) {
        RhiDevice.DestroyTexture(Targets.ViewportColor);
        Targets.ViewportColor = {};
    }
    if (Targets.ViewportDepth.IsValid()) {
        RhiDevice.DestroyTexture(Targets.ViewportDepth);
        Targets.ViewportDepth = {};
    }
    UnregisterAndDestroyTexture(Targets.HdrSceneColor, Targets.HdrSceneBindless);
    UnregisterAndDestroyTexture(Targets.VelocityTexture, Targets.VelocityBindless);
    UnregisterAndDestroyTexture(Targets.LdrPostTemporary, Targets.LdrPostTemporaryBindless);
    UnregisterAndDestroyTexture(Targets.SelectionMaskTexture, Targets.SelectionMaskBindless);
    UnregisterAndDestroyTexture(Targets.ParticleReactiveTexture, Targets.ParticleReactiveBindless);
    UnregisterAndDestroyTexture(Targets.ParticleRefractionShift, Targets.ParticleRefractionShiftBindless);
    UnregisterAndDestroyTexture(Targets.RefractedHdrColor, Targets.RefractedHdrBindless);
    for (u32 Index = 0; Index < 2u; ++Index) {
        UnregisterAndDestroyTexture(Targets.TaaHistory[Index], Targets.TaaHistoryBindless[Index]);
        Targets.TaaHistoryStates[Index] = rhi::ResourceState::Undefined;
    }
    UnregisterAndDestroyTexture(Targets.PrepassDepth, Targets.PrepassDepthBindless);
    UnregisterAndDestroyTexture(Targets.ToonHairDepth, Targets.ToonHairDepthBindless);
    UnregisterAndDestroyTexture(Targets.PrepassNormalRoughness, Targets.PrepassNormalRoughnessBindless);
    Targets.PrepassNormalRoughnessState = rhi::ResourceState::Undefined;
    DestroyScreenReflectionTargets();
    for (u32 Index = 0; Index < 2u; ++Index) {
        UnregisterAndDestroyTexture(Targets.ScreenOcclusion[Index], Targets.ScreenOcclusionBindless[Index]);
        Targets.ScreenOcclusionStates[Index] = rhi::ResourceState::Undefined;
    }
    UnregisterAndDestroyTexture(Targets.DofColor, Targets.DofColorBindless);
    UnregisterAndDestroyTexture(Targets.MotionBlurColor, Targets.MotionBlurColorBindless);
    DestroyBloomChain(Targets.BloomChain);
    DestroyBloomChain(Targets.DiffusionChain);
    Targets.PrepassDepthState = rhi::ResourceState::Undefined;
    Targets.ToonHairDepthState = rhi::ResourceState::Undefined;
    Targets.DofColorState = rhi::ResourceState::Undefined;
    Targets.MotionBlurColorState = rhi::ResourceState::Undefined;
    Targets.ViewportColorState = rhi::ResourceState::Undefined;
    Targets.ViewportDepthState = rhi::ResourceState::Undefined;
    Targets.HdrColorState = rhi::ResourceState::Undefined;
    Targets.VelocityState = rhi::ResourceState::Undefined;
    Targets.LdrTemporaryState = rhi::ResourceState::Undefined;
    Targets.SelectionMaskState = rhi::ResourceState::Undefined;
    Targets.ParticleReactiveState = rhi::ResourceState::Undefined;
    Targets.ParticleRefractionShiftState = rhi::ResourceState::Undefined;
    Targets.RefractedHdrColorState = rhi::ResourceState::Undefined;
    Targets.TaaHistoryValid = false;
    CameraHistory.HasPreviousCamera = false;
}

void Renderer::ImplState::CreateViewportPrepassTargets(u32 NewViewW, u32 NewViewH) {
    Targets.PrepassDepth = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::D32FloatS8Uint,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "DepthStencilPrepassTarget",
        }
    );
    if (Targets.PrepassDepth.IsValid()) {
        Targets.PrepassDepthBindless = RhiDevice.RegisterBindlessTexture(Targets.PrepassDepth, NearestClampSampler);
    }
    Targets.ToonHairDepth = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ToonHairDepthTarget",
        }
    );
    if (Targets.ToonHairDepth.IsValid()) {
        Targets.ToonHairDepthBindless = RhiDevice.RegisterBindlessTexture(Targets.ToonHairDepth, NearestClampSampler);
    }
    Targets.PrepassNormalRoughness = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = PrepassNormalRoughnessFormat,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "PrepassNormalRoughnessTarget",
        }
    );
    if (Targets.PrepassNormalRoughness.IsValid()) {
        Targets.PrepassNormalRoughnessBindless =
            RhiDevice.RegisterBindlessTexture(Targets.PrepassNormalRoughness, NearestClampSampler);
    }
    for (u32 Index = 0; Index < 2u; ++Index) {
        Targets.ScreenOcclusion[Index] = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RG16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = (Index == 0u) ? "ScreenOcclusionRawTarget" : "ScreenOcclusionTarget",
            }
        );
        if (Targets.ScreenOcclusion[Index].IsValid()) {
            Targets.ScreenOcclusionBindless[Index] =
                RhiDevice.RegisterBindlessTexture(Targets.ScreenOcclusion[Index], NearestClampSampler);
        }
    }
}

bool Renderer::ImplState::RecreateViewportTargets(u32 NewViewW, u32 NewViewH) {
    NewViewW = std::max(1u, NewViewW);
    NewViewH = std::max(1u, NewViewH);
    if (Targets.HdrSceneColor.IsValid() && ViewportWidth == NewViewW && ViewportHeight == NewViewH) {
        return true;
    }
    PLANA_PROFILE_SCOPE("Renderer::RecreateViewportTargets");
    DestroyViewportTargets();

    Targets.ViewportColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage =
                rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSource,
            .DebugName = "ViewportColorTarget",
        }
    );
    Targets.ViewportDepth = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ViewportDepthTarget",
        }
    );
    if (Targets.ViewportDepthBindless == rhi::Device::InvalidBindlessIndex) {
        Targets.ViewportDepthBindless = RhiDevice.RegisterBindlessTexture(Targets.ViewportDepth, NearestClampSampler);
    } else {
        RhiDevice.UpdateBindlessTexture(Targets.ViewportDepthBindless, Targets.ViewportDepth, NearestClampSampler);
    }

    CreateViewportPrepassTargets(NewViewW, NewViewH);
    Targets.DofColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "BokehDofColorTarget",
        }
    );
    if (Targets.DofColor.IsValid()) {
        Targets.DofColorBindless = RhiDevice.RegisterBindlessTexture(Targets.DofColor, LinearClampSampler);
    }
    Targets.MotionBlurColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "MotionBlurColorTarget",
        }
    );
    if (Targets.MotionBlurColor.IsValid()) {
        Targets.MotionBlurColorBindless =
            RhiDevice.RegisterBindlessTexture(Targets.MotionBlurColor, LinearClampSampler);
    }
    CreateBloomChain(Targets.BloomChain, "Bloom", NewViewW, NewViewH);
    Targets.HdrSceneColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "HdrSceneColorTarget",
        }
    );
    Targets.VelocityTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "VelocityBufferTarget",
        }
    );
    Targets.LdrPostTemporary = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "LdrToneMappedTemporary",
        }
    );
    Targets.SelectionMaskTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::R8Unorm,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "SelectionMaskTarget",
        }
    );
    Targets.ParticleReactiveTexture = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::R8Unorm,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ParticleReactiveTarget",
        }
    );
    Targets.ParticleRefractionShift = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "ParticleRefractionShiftTarget",
        }
    );
    Targets.RefractedHdrColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewViewW,
            .Height = NewViewH,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "RefractedHdrColorTarget",
        }
    );

    for (u32 Index = 0; Index < 2u; ++Index) {
        Targets.TaaHistory[Index] = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = Index == 0u ? "TaaHistoryA" : "TaaHistoryB",
            }
        );
        Targets.TaaHistoryBindless[Index] =
            RhiDevice.RegisterBindlessTexture(Targets.TaaHistory[Index], LinearClampSampler);
    }

    if (Targets.ViewportColorBindless == rhi::Device::InvalidBindlessIndex) {
        Targets.ViewportColorBindless = RhiDevice.RegisterBindlessTexture(Targets.ViewportColor, LinearClampSampler);
    } else {
        RhiDevice.UpdateBindlessTexture(Targets.ViewportColorBindless, Targets.ViewportColor, LinearClampSampler);
    }
    Targets.HdrSceneBindless = RhiDevice.RegisterBindlessTexture(Targets.HdrSceneColor, LinearClampSampler);
    Targets.VelocityBindless = RhiDevice.RegisterBindlessTexture(Targets.VelocityTexture, LinearClampSampler);
    Targets.LdrPostTemporaryBindless = RhiDevice.RegisterBindlessTexture(Targets.LdrPostTemporary, LinearClampSampler);
    Targets.SelectionMaskBindless = RhiDevice.RegisterBindlessTexture(Targets.SelectionMaskTexture, LinearClampSampler);
    Targets.ParticleReactiveBindless =
        RhiDevice.RegisterBindlessTexture(Targets.ParticleReactiveTexture, LinearClampSampler);
    Targets.ParticleRefractionShiftBindless =
        RhiDevice.RegisterBindlessTexture(Targets.ParticleRefractionShift, LinearClampSampler);
    Targets.RefractedHdrBindless = RhiDevice.RegisterBindlessTexture(Targets.RefractedHdrColor, LinearClampSampler);

    ViewportWidth = NewViewW;
    ViewportHeight = NewViewH;

    return Targets.ViewportColor.IsValid() && Targets.ViewportDepth.IsValid() && Targets.HdrSceneColor.IsValid() &&
        Targets.VelocityTexture.IsValid() && Targets.LdrPostTemporary.IsValid() &&
        Targets.SelectionMaskTexture.IsValid() && Targets.ParticleReactiveTexture.IsValid() &&
        Targets.ParticleRefractionShift.IsValid() && Targets.RefractedHdrColor.IsValid() &&
        Targets.TaaHistory[0].IsValid() && Targets.TaaHistory[1].IsValid();
}

bool Renderer::ImplState::RecreateRenderTargets(u32 NewWidth, u32 NewHeight) {
    if (NewWidth == 0 || NewHeight == 0) {
        return false;
    }
    if (Targets.SceneColor.IsValid() && TargetWidth == NewWidth && TargetHeight == NewHeight) {
        return true;
    }

    RhiDevice.WaitIdle();
    if (Targets.SceneColor.IsValid()) {
        RhiDevice.DestroyTexture(Targets.SceneColor);
        Targets.SceneColor = {};
    }
    if (Targets.SceneDepth.IsValid()) {
        RhiDevice.DestroyTexture(Targets.SceneDepth);
        Targets.SceneDepth = {};
    }
    if (Targets.ReadbackBuffer.IsValid()) {
        RhiDevice.DestroyBuffer(Targets.ReadbackBuffer);
        Targets.ReadbackBuffer = {};
    }
    Targets.SceneColorState = rhi::ResourceState::Undefined;
    Targets.SceneDepthState = rhi::ResourceState::Undefined;

    Targets.SceneColor = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewWidth,
            .Height = NewHeight,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage =
                rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSource | rhi::TextureUsage::Sampled,
            .DebugName = "SceneColorTarget",
        }
    );
    Targets.SceneDepth = RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = NewWidth,
            .Height = NewHeight,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "SceneDepthTarget",
        }
    );
    if (Targets.SceneDepthBindless == rhi::Device::InvalidBindlessIndex) {
        Targets.SceneDepthBindless = RhiDevice.RegisterBindlessTexture(Targets.SceneDepth, NearestClampSampler);
    } else {
        RhiDevice.UpdateBindlessTexture(Targets.SceneDepthBindless, Targets.SceneDepth, NearestClampSampler);
    }
    if (Targets.SceneColorBindless == rhi::Device::InvalidBindlessIndex) {
        Targets.SceneColorBindless = RhiDevice.RegisterBindlessTexture(Targets.SceneColor, LinearClampSampler);
    } else {
        RhiDevice.UpdateBindlessTexture(Targets.SceneColorBindless, Targets.SceneColor, LinearClampSampler);
    }

    const u64 ReadbackBytes = static_cast<u64>(NewWidth) * static_cast<u64>(NewHeight) * 4ULL;
    Targets.ReadbackBuffer = RhiDevice.CreateBuffer(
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

    return Targets.SceneColor.IsValid() && Targets.SceneDepth.IsValid() && Targets.ReadbackBuffer.IsValid();
}

bool Renderer::ImplState::EnsureGpuStorageBuffer(
    rhi::BufferHandle& Buffer,
    u32& Bindless,
    usize SizeBytes,
    const char* Name
) {
    if (Buffer.IsValid()) {
        RhiDevice.WaitIdle();
        RhiDevice.UnregisterBindlessStorageBuffer(Bindless);
        RhiDevice.DestroyBuffer(Buffer);
        Bindless = rhi::Device::InvalidBindlessIndex;
    }
    Buffer = RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = Name,
        }
    );
    if (!Buffer.IsValid()) {
        return false;
    }
    Bindless = RhiDevice.RegisterBindlessStorageBuffer(Buffer);
    return true;
}

}  // namespace plana::render
