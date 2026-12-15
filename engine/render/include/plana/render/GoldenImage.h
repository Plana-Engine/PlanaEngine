#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render {

struct ImageRgba8 {
    u32 Width = 0;
    u32 Height = 0;
    std::vector<u8> Pixels;

    [[nodiscard]] bool IsValid() const noexcept {
        return Width > 0 && Height > 0 &&
            Pixels.size() == static_cast<usize>(Width) * static_cast<usize>(Height) * 4ULL;
    }
};

struct GoldenDiffThresholds {
    f64 MaxRmse = 0.025;
    f64 MinSsim = 0.965;
};

struct ImageDiffResult {
    bool Passed = false;
    bool DimensionsMatch = false;
    f64 Rmse = 1.0;
    f64 PsnrDb = 0.0;
    f64 Ssim = 0.0;
    u8 MaxChannelDelta = 255;
    f64 DifferingPixelRatio = 1.0;

    [[nodiscard]] core::Json ToJson() const;
};

inline constexpr std::string_view CaptureMetadataPngKey = "plana_capture";

[[nodiscard]] core::Result<std::vector<u8>> EncodePng(const ImageRgba8& Image, std::string_view CaptureMetadataText);
[[nodiscard]] core::Result<void> SavePng(
    const std::filesystem::path& FilePath,
    const ImageRgba8& Image,
    std::string_view CaptureMetadataText = {}
);
// The capture metadata text EncodePng wrote; NotFound when the PNG has none.
[[nodiscard]] core::Result<std::string> ReadPngCaptureMetadata(const std::filesystem::path& FilePath);
[[nodiscard]] core::Result<ImageRgba8> LoadPng(const std::filesystem::path& FilePath);

[[nodiscard]] ImageDiffResult CompareGoldenImage(
    const ImageRgba8& Actual,
    const ImageRgba8& Expected,
    const GoldenDiffThresholds& Thresholds = GoldenDiffThresholds{},
    ImageRgba8* OutDiffHeatmap = nullptr
);

}  // namespace plana::render
