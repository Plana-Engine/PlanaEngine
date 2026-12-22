#pragma once

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/render/GoldenImage.h"

namespace plana::render {
class Renderer;
}  // namespace plana::render

namespace plana::runtime {
class Runtime;
}  // namespace plana::runtime

namespace plana::test {

// True when the `PLANA_REQUIRE_GPU` environment variable is set to anything but empty or "0". CI sets it on
// runners that have a Vulkan 1.3 ICD (Linux Lavapipe), so a GPU test that cannot initialize fails there instead
// of being skipped.
[[nodiscard]] bool IsGpuRequired();

[[nodiscard]] bool IsGoldenCaptureRequested();

[[nodiscard]] std::filesystem::path GetGoldenDirectory();

void TurnOffAntiAliasingForGolden(runtime::Runtime& Engine);

// Goldens are Lavapipe frames (CI's software rasterizer, Linux headless-debug build job). Lavapipe against them is the
// same renderer drawing the same deterministic frame, so the thresholds are tight; a hardware GPU gets the relaxed
// hardware <-> Lavapipe thresholds.
[[nodiscard]] render::GoldenDiffThresholds GetGoldenThresholds(bool SoftwareRasterizer);

void CheckGoldenImage(std::string_view GoldenFileName, const render::ImageRgba8& Captured, bool SoftwareRasterizer);

[[nodiscard]] double MeanAbsoluteDifference(const render::ImageRgba8& Left, const render::ImageRgba8& Right);

[[nodiscard]] double MeanLuma(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1);

[[nodiscard]] bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName);

std::filesystem::path SaveTestImage(std::string_view FileStem, const render::ImageRgba8& Image);

[[nodiscard]] bool IsTestImageDirectorySet();

std::string DescribeRequiredGpuFailure(std::string_view Reason);

}  // namespace plana::test

#define PLANA_TEST_GPU_UNAVAILABLE(Reason) \
    do { \
        if (::plana::test::IsGpuRequired()) { \
            FAIL(::plana::test::DescribeRequiredGpuFailure((Reason))); \
        } \
        SKIP((Reason)); \
    } while (false)
