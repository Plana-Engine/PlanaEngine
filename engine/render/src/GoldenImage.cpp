#include "plana/render/GoldenImage.h"

#include <lodepng.h>

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/Log.h"

namespace plana::render {

namespace {

f64 ComputeLuma(const u8* Rgba) noexcept {
    const f64 R = static_cast<f64>(Rgba[0]) / 255.0;
    const f64 G = static_cast<f64>(Rgba[1]) / 255.0;
    const f64 B = static_cast<f64>(Rgba[2]) / 255.0;
    return 0.2126 * R + 0.7152 * G + 0.0722 * B;
}

// Block-averaged 8x8 Structural Similarity Index (Wang et al. 2004, L = 1.0).
f64 ComputeMeanSsim(const ImageRgba8& ImgA, const ImageRgba8& ImgB) noexcept {
    constexpr u32 WindowSize = 8;
    constexpr f64 C1 = (0.01 * 1.0) * (0.01 * 1.0);
    constexpr f64 C2 = (0.03 * 1.0) * (0.03 * 1.0);

    const u32 Width = ImgA.Width;
    const u32 Height = ImgA.Height;
    if (Width == 0 || Height == 0) {
        return 0.0;
    }

    f64 SsimAccum = 0.0;
    u64 BlockCount = 0;

    for (u32 BaseY = 0; BaseY < Height; BaseY += WindowSize) {
        const u32 EndY = std::min(BaseY + WindowSize, Height);
        for (u32 BaseX = 0; BaseX < Width; BaseX += WindowSize) {
            const u32 EndX = std::min(BaseX + WindowSize, Width);
            const u32 Count = (EndX - BaseX) * (EndY - BaseY);
            if (Count == 0) {
                continue;
            }

            f64 SumA = 0.0;
            f64 SumB = 0.0;
            for (u32 Py = BaseY; Py < EndY; ++Py) {
                for (u32 Px = BaseX; Px < EndX; ++Px) {
                    const usize Offset =
                        (static_cast<usize>(Py) * Width + static_cast<usize>(Px)) * 4ULL;
                    SumA += ComputeLuma(&ImgA.Pixels[Offset]);
                    SumB += ComputeLuma(&ImgB.Pixels[Offset]);
                }
            }

            const f64 MeanA = SumA / static_cast<f64>(Count);
            const f64 MeanB = SumB / static_cast<f64>(Count);

            f64 VarA = 0.0;
            f64 VarB = 0.0;
            f64 Covar = 0.0;
            for (u32 Py = BaseY; Py < EndY; ++Py) {
                for (u32 Px = BaseX; Px < EndX; ++Px) {
                    const usize Offset =
                        (static_cast<usize>(Py) * Width + static_cast<usize>(Px)) * 4ULL;
                    const f64 DiffA = ComputeLuma(&ImgA.Pixels[Offset]) - MeanA;
                    const f64 DiffB = ComputeLuma(&ImgB.Pixels[Offset]) - MeanB;
                    VarA += DiffA * DiffA;
                    VarB += DiffB * DiffB;
                    Covar += DiffA * DiffB;
                }
            }

            const f64 InvN = 1.0 / static_cast<f64>(Count);
            VarA *= InvN;
            VarB *= InvN;
            Covar *= InvN;

            const f64 Numerator = (2.0 * MeanA * MeanB + C1) * (2.0 * Covar + C2);
            const f64 Denominator = (MeanA * MeanA + MeanB * MeanB + C1) * (VarA + VarB + C2);
            SsimAccum += (Denominator > 0.0) ? (Numerator / Denominator) : 1.0;
            ++BlockCount;
        }
    }

    return BlockCount > 0 ? (SsimAccum / static_cast<f64>(BlockCount)) : 0.0;
}

}  // namespace

nlohmann::json ImageDiffResult::ToJson() const {
    return nlohmann::json{
        {"passed", Passed},
        {"dimensions_match", DimensionsMatch},
        {"rmse", Rmse},
        {"psnr_db", PsnrDb},
        {"ssim", Ssim},
        {"max_channel_delta", MaxChannelDelta},
        {"differing_pixel_ratio", DifferingPixelRatio},
    };
}

bool SavePng(const std::filesystem::path& FilePath, const ImageRgba8& Image) {
    if (!Image.IsValid() || FilePath.empty()) {
        return false;
    }

    std::error_code Ec;
    const std::filesystem::path Parent = FilePath.parent_path();
    if (!Parent.empty()) {
        std::filesystem::create_directories(Parent, Ec);
    }

    const unsigned Error =
        lodepng::encode(FilePath.string(), Image.Pixels, Image.Width, Image.Height);
    if (Error != 0) {
        PLANA_LOG_ERROR("GoldenImage", "Failed to save PNG '{}': {}", FilePath.string(),
                        lodepng_error_text(Error));
        return false;
    }
    return true;
}

bool LoadPng(const std::filesystem::path& FilePath, ImageRgba8& OutImage) {
    OutImage = ImageRgba8{};
    if (FilePath.empty()) {
        return false;
    }

    unsigned Width = 0;
    unsigned Height = 0;
    std::vector<u8> Decoded;
    const unsigned Error = lodepng::decode(Decoded, Width, Height, FilePath.string());
    if (Error != 0) {
        PLANA_LOG_ERROR("GoldenImage", "Failed to load PNG '{}': {}", FilePath.string(),
                        lodepng_error_text(Error));
        return false;
    }

    OutImage.Width = Width;
    OutImage.Height = Height;
    OutImage.Pixels = std::move(Decoded);
    return OutImage.IsValid();
}

ImageDiffResult CompareGoldenImage(const ImageRgba8& Actual, const ImageRgba8& Expected,
                                   const GoldenDiffThresholds& Thresholds,
                                   ImageRgba8* OutDiffHeatmap) {
    ImageDiffResult Result{};
    if (!Actual.IsValid() || !Expected.IsValid()) {
        return Result;
    }

    if (Actual.Width != Expected.Width || Actual.Height != Expected.Height) {
        Result.DimensionsMatch = false;
        return Result;
    }

    Result.DimensionsMatch = true;
    const usize PixelCount = static_cast<usize>(Actual.Width) * static_cast<usize>(Actual.Height);

    if (OutDiffHeatmap != nullptr) {
        OutDiffHeatmap->Width = Actual.Width;
        OutDiffHeatmap->Height = Actual.Height;
        OutDiffHeatmap->Pixels.resize(PixelCount * 4ULL, 255);
    }

    f64 SumSquaredError = 0.0;
    u8 MaxDelta = 0;
    usize DifferingPixels = 0;

    for (usize PxIdx = 0; PxIdx < PixelCount; ++PxIdx) {
        const usize Base = PxIdx * 4ULL;
        u8 PixelMaxDelta = 0;
        for (usize Chan = 0; Chan < 4ULL; ++Chan) {
            const i32 Diff = static_cast<i32>(Actual.Pixels[Base + Chan]) -
                             static_cast<i32>(Expected.Pixels[Base + Chan]);
            const auto AbsDiff = static_cast<u8>(std::abs(Diff));
            PixelMaxDelta = std::max(PixelMaxDelta, AbsDiff);
            MaxDelta = std::max(MaxDelta, AbsDiff);

            const f64 NormDiff = static_cast<f64>(Diff) / 255.0;
            SumSquaredError += NormDiff * NormDiff;
        }

        if (PixelMaxDelta > 0) {
            ++DifferingPixels;
        }

        if (OutDiffHeatmap != nullptr) {
            const u8 Amplified = static_cast<u8>(std::min<u32>(255u, PixelMaxDelta * 4u));
            OutDiffHeatmap->Pixels[Base + 0] = Amplified;
            OutDiffHeatmap->Pixels[Base + 1] = static_cast<u8>(Actual.Pixels[Base + 1] / 4u);
            OutDiffHeatmap->Pixels[Base + 2] =
                static_cast<u8>(255u - Amplified > 0 ? (255u - Amplified) / 4u : 0u);
            OutDiffHeatmap->Pixels[Base + 3] = 255u;
        }
    }

    const f64 Mse = SumSquaredError / static_cast<f64>(PixelCount * 4ULL);
    Result.Rmse = std::sqrt(Mse);
    Result.PsnrDb = (Mse > 1e-12) ? (-10.0 * std::log10(Mse)) : 99.0;
    Result.Ssim = ComputeMeanSsim(Actual, Expected);
    Result.MaxChannelDelta = MaxDelta;
    Result.DifferingPixelRatio = static_cast<f64>(DifferingPixels) / static_cast<f64>(PixelCount);

    Result.Passed = (Result.Rmse <= Thresholds.MaxRmse) && (Result.Ssim >= Thresholds.MinSsim);
    return Result;
}

}  // namespace plana::render
