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

// One row per part in each third of the picture: the base color with how far it is lit in alpha, the two shades with
// how far the first one goes in alpha, and the highlight color.
std::vector<u8> BakeToonRampAtlas(
    const std::array<RenderToonRampRow, ToonRampRowCount>& RampRows,
    const core::Vec3& CoolTint,
    f32 CoolBlend
) {
    std::vector<u8> Pixels(static_cast<usize>(ToonRampAtlasWidth) * ToonRampAtlasHeight * 4ULL, 255u);
    const core::Vec3 Cool = glm::mix(core::Vec3{1.0f, 1.0f, 1.0f}, CoolTint, CoolBlend);
    for (u32 Row = 0; Row < ToonRampRowCount; ++Row) {
        const RenderToonRampRow& RampRow = RampRows[Row];
        const f32 FirstSoft = std::max(RampRow.FirstShadeSoftnessRatio, 1e-3f);
        const f32 SecondSoft = std::max(RampRow.SecondShadeSoftnessRatio, 1e-3f);
        for (u32 Px = 0; Px < ToonRampAtlasWidth; ++Px) {
            const f32 U = (static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonRampAtlasWidth);
            const f32 Lit =
                SmoothStep(RampRow.FirstShadeAmountRatio - FirstSoft, RampRow.FirstShadeAmountRatio + FirstSoft, U);
            const f32 First =
                SmoothStep(RampRow.SecondShadeAmountRatio - SecondSoft, RampRow.SecondShadeAmountRatio + SecondSoft, U);
            const core::Vec3 Shade = glm::mix(RampRow.SecondShadeTint, RampRow.FirstShadeTint, First) * Cool;

            WritePixel(Pixels, ToonRampAtlasWidth, Px, Row, core::Vec4{RampRow.BaseTint, Lit});
            WritePixel(Pixels, ToonRampAtlasWidth, Px, Row + ToonRampRowCount, core::Vec4{Shade, First});
            WritePixel(
                Pixels,
                ToonRampAtlasWidth,
                Px,
                Row + ToonRampRowCount * 2u,
                core::Vec4{RampRow.HighlightTint, 1.0f}
            );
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
    const core::Vec3 CoolTint = glm::max(Toon.Shading.Light.ShadowCoolTint, core::Vec3{0.0f, 0.0f, 0.0f});
    const f32 CoolBlend = std::clamp(Toon.Shading.Light.ShadowCoolBlend, 0.0f, 1.0f);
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

bool Renderer::ImplState::EnsureAreaLightTable() {
    if (LookTextures.AreaLightTable.IsValid()) {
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
    const core::Result<SampledTexture> Table = CreateSampledTexture2D(
        RhiDevice,
        LinearClampSampler,
        core::UVec2{TableSize * 3u, TableSize},
        rhi::Format::RGBA16Float,
        std::as_bytes(std::span(Bytes)).subspan(HeaderBytes),
        "AreaLightTable"
    );
    if (!Table) {
        PLANA_LOG_ERROR("The table of the area lights was not created: {}", Table.error().Message);
        return false;
    }
    LookTextures.AreaLightTable = *Table;
    return true;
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
