#include "RendererState.h"

namespace plana::render {

namespace {

f32 SmoothStep(f32 Edge0, f32 Edge1, f32 Value) {
    const f32 Range = std::max(Edge1 - Edge0, 1e-5f);
    const f32 T = std::clamp((Value - Edge0) / Range, 0.0f, 1.0f);
    return T * T * (3.0f - 2.0f * T);
}

void WritePixel(std::vector<u8>& PixelsRgba8, u32 Width, u32 X, u32 Y, const core::Vec4& Color) {
    const usize First = (static_cast<usize>(Y) * Width + X) * 4u;
    for (i32 Channel = 0; Channel < 4; ++Channel) {
        PixelsRgba8[First + static_cast<usize>(Channel)] =
            static_cast<u8>(std::lround(std::clamp(Color[Channel], 0.0f, 1.0f) * 255.0f));
    }
}

// The upper half holds one row per ramp for the lit and shadow bands, the lower half the shadow and deep shadow bands.
std::vector<u8> BakeToonRampAtlas(
    const std::array<RenderToonRampRow, ToonRampRowCount>& RampRows,
    const core::Vec3& CoolTint,
    f32 CoolBlend
) {
    std::vector<u8> Pixels(static_cast<usize>(ToonRampAtlasWidth) * ToonRampAtlasHeight * 4ULL, 255u);
    for (u32 Row = 0; Row < ToonRampRowCount; ++Row) {
        const RenderToonRampRow& RampRow = RampRows[Row];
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

            WritePixel(Pixels, ToonRampAtlasWidth, Px, Row, core::Vec4{PrimaryTint, Lit});
            WritePixel(Pixels, ToonRampAtlasWidth, Px, Row + ToonRampRowCount, core::Vec4{ShadowBandTint, Deep});
        }
    }
    return Pixels;
}

std::vector<u8> BakeToonMatCap() {
    const core::Vec3 KeyLight = glm::normalize(core::Vec3{-0.45f, 0.55f, 0.70f});
    std::vector<u8> Pixels(static_cast<usize>(ToonMatCapDimension) * ToonMatCapDimension * 4ULL, 255u);
    for (u32 Py = 0; Py < ToonMatCapDimension; ++Py) {
        for (u32 Px = 0; Px < ToonMatCapDimension; ++Px) {
            const f32 Nx = ((static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f - 1.0f;
            const f32 Ny = 1.0f - ((static_cast<f32>(Py) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f;
            const f32 RadiusSquared = std::min(Nx * Nx + Ny * Ny, 1.0f);
            const core::Vec3 Normal{Nx, Ny, std::sqrt(1.0f - RadiusSquared)};
            const core::Vec3 Reflected = glm::reflect(core::Axis::Forward, Normal);
            const f32 Sky = glm::smoothstep(-0.30f, -0.08f, Ny);
            const f32 Horizon = glm::smoothstep(0.08f, 0.16f, Ny) * (1.0f - glm::smoothstep(0.42f, 0.56f, Ny));
            const f32 Highlight = glm::smoothstep(0.80f, 0.88f, glm::dot(Reflected, KeyLight));
            const f32 Fresnel = std::pow(1.0f - Normal.z, 3.0f);
            const f32 Value =
                std::min(glm::mix(0.12f, 0.40f, Sky) + 0.55f * Horizon + Highlight + 0.22f * Fresnel, 1.0f);
            WritePixel(Pixels, ToonMatCapDimension, Px, Py, core::Vec4{Value, Value, Value, 1.0f});
        }
    }
    return Pixels;
}

}  // namespace

bool Renderer::ImplState::ReplaceLookTexture(
    SampledTexture& Texture,
    core::UVec2 Size,
    const std::vector<u8>& PixelsRgba8,
    const char* DebugName
) {
    const core::Result<SampledTexture> Created = CreateSampledTexture2D(
        RhiDevice,
        LinearClampSampler,
        Size,
        rhi::Format::RGBA8Unorm,
        std::as_bytes(std::span(PixelsRgba8)),
        DebugName
    );
    if (!Created) {
        PLANA_LOG_ERROR("{}: {}", DebugName, Created.error().Message);
        return false;
    }
    DestroySampledTexture(RhiDevice, Texture);
    Texture = *Created;
    return true;
}

void Renderer::ImplState::UpdateToonRampAtlas(const RenderToonSettings& Toon) {
    const core::Vec3 CoolTint = glm::max(Toon.Shading.ShadowCoolTint, core::Vec3{0.0f, 0.0f, 0.0f});
    const f32 CoolBlend = std::clamp(Toon.Shading.ShadowCoolBlend, 0.0f, 1.0f);
    if (LookTextures.ToonRampAtlas.IsValid() && LookTextures.BakedToonRampRows == Toon.RampRows &&
        LookTextures.BakedToonCoolTint == CoolTint && LookTextures.BakedToonCoolBlend == CoolBlend) {
        return;
    }
    if (ReplaceLookTexture(
            LookTextures.ToonRampAtlas,
            core::UVec2{ToonRampAtlasWidth, ToonRampAtlasHeight},
            BakeToonRampAtlas(Toon.RampRows, CoolTint, CoolBlend),
            "ToonRampLutAtlas"
        )) {
        LookTextures.BakedToonRampRows = Toon.RampRows;
        LookTextures.BakedToonCoolTint = CoolTint;
        LookTextures.BakedToonCoolBlend = CoolBlend;
        ++LookTextures.ToonRampBakeCount;
    }
}

void Renderer::ImplState::EnsureToonMatCap() {
    LookTextures.ToonMatCapBaked = LookTextures.ToonMatCapBaked ||
        ReplaceLookTexture(LookTextures.ToonMatCap,
                           core::UVec2{ToonMatCapDimension, ToonMatCapDimension},
                           BakeToonMatCap(),
                           "ToonProceduralMatCap");
}

void Renderer::ImplState::EnsureTonyLut() {
    if (LookTextures.TonyLutAttempted) {
        return;
    }
    LookTextures.TonyLutAttempted = true;
    core::Result<SampledTexture> Loaded = LoadTonyLut();
    if (Loaded) {
        LookTextures.TonyLut = *Loaded;
    } else {
        PLANA_LOG_WARN(
            "Tony McMapface LUT '{}' unavailable ({}); TonyMcMapface falls back to Neutral",
            TonyMcMapfaceLutFileName,
            Loaded.error().Message
        );
    }
}

core::Result<SampledTexture> Renderer::ImplState::LoadTonyLut() {
    const std::vector<u8> Bytes = ShaderFiles.ReadDataFile(TonyMcMapfaceLutFileName);
    if (Bytes.empty()) {
        return core::Fail(core::ErrorCode::NotFound, "file not found");
    }
    const core::Result<DecodedLut3D> Lut = DecodeRgb9e5DdsLut(Bytes);
    if (!Lut) {
        return core::Fail(Lut.error());
    }
    const std::vector<u16> Strip = BuildLutStripRgba16F(*Lut);
    return CreateSampledTexture2D(
        RhiDevice,
        LinearClampSampler,
        core::UVec2{Lut->Size * Lut->Size, Lut->Size},
        rhi::Format::RGBA16Float,
        std::as_bytes(std::span(Strip)),
        "TonyMcMapfaceLutStrip"
    );
}

void Renderer::ImplState::UpdateColorLut(const RenderColorGradingSettings& Grading) {
    const bool HasLut = Grading.Enabled && Grading.LutSize >= 2u && Grading.LutStripRgba8 != nullptr &&
        Grading.LutStripRgba8->size() == static_cast<usize>(Grading.LutSize) * Grading.LutSize * Grading.LutSize * 4ULL;
    if (!HasLut) {
        LookTextures.UploadedLutSize = 0;
        return;
    }
    if (LookTextures.ColorLut.IsValid() && LookTextures.UploadedLutRevision == Grading.LutRevision &&
        LookTextures.UploadedLutSize == Grading.LutSize) {
        return;
    }
    if (ReplaceLookTexture(
            LookTextures.ColorLut,
            core::UVec2{Grading.LutSize * Grading.LutSize, Grading.LutSize},
            *Grading.LutStripRgba8,
            "ColorGradingLutStrip"
        )) {
        LookTextures.UploadedLutRevision = Grading.LutRevision;
        LookTextures.UploadedLutSize = Grading.LutSize;
    } else {
        LookTextures.UploadedLutSize = 0;
    }
}

}  // namespace plana::render
