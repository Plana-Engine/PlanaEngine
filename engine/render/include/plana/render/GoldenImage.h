#pragma once

#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <vector>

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
    // Default thresholds tolerate minor hardware GPU <-> CI software rasterizer (Lavapipe)
    // sub-pixel edge/interpolation differences while catching visual regressions.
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

    [[nodiscard]] nlohmann::json ToJson() const;
};

[[nodiscard]] bool SavePng(const std::filesystem::path& FilePath, const ImageRgba8& Image);
[[nodiscard]] bool LoadPng(const std::filesystem::path& FilePath, ImageRgba8& OutImage);

[[nodiscard]] ImageDiffResult CompareGoldenImage(
    const ImageRgba8& Actual,
    const ImageRgba8& Expected,
    const GoldenDiffThresholds& Thresholds = GoldenDiffThresholds{},
    ImageRgba8* OutDiffHeatmap = nullptr
);

}  // namespace plana::render
