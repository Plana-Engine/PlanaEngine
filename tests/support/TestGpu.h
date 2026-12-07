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

namespace plana::test {

// Value of the environment variable Name, or empty when it is unset.

// True when the `PLANA_REQUIRE_GPU` environment variable is set to anything but empty or "0". CI sets it on
// runners that have a Vulkan 1.3 ICD (Linux Lavapipe), so a GPU test that cannot initialize fails there instead
// of being skipped.
[[nodiscard]] bool IsGpuRequired();

// True when `PLANA_CAPTURE_GOLDENS` is set to anything but empty or "0": golden tests whose PNG is missing save
// the captured frame as the new golden (on the reference PC) instead of skipping.
[[nodiscard]] bool IsGoldenCaptureRequested();

// Directory of the committed golden PNGs (tests/golden).
[[nodiscard]] std::filesystem::path GetGoldenDirectory();

// For a golden test, call after capturing the frame. Returns false when GoldenPath exists: compare against it (the
// frame is also saved with SaveTestImage as golden_<stem>).
// When the golden is missing and `PLANA_CAPTURE_GOLDENS` is set, saves Captured as the new golden and returns true
// (nothing to compare). When the golden is missing otherwise, saves Captured with SaveTestImage as
// missing_golden_<stem> (CI: test-images artifact and GOLDEN64 log lines) and fails the test: a missing golden never
// passes.
[[nodiscard]] bool CaptureGoldenIfMissing(const std::filesystem::path& GoldenPath, const render::ImageRgba8& Captured);

// Mean absolute difference per color channel (alpha ignored) of two captures, in 0..1. Fails the test when the
// images are empty or differ in size, so a broken capture never reads as "no difference".
[[nodiscard]] double MeanAbsoluteDifference(const render::ImageRgba8& Left, const render::ImageRgba8& Right);

// Mean Rec.709 luma of the pixels X0..X1-1, Y0..Y1-1 of Image, in 0..1 (0 for an empty rectangle).
[[nodiscard]] double MeanLuma(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1);

// True when the renderer's last frame scheduled a render graph pass named PassName.
[[nodiscard]] bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName);

// When `PLANA_TEST_IMAGE_DIR` names a directory, saves Image there as <FileStem>.png (creating the directory) so a
// reviewer can look at a visual test's frames; CI uploads that directory as the `test-images` artifact. Returns the
// path written, or empty when the variable is unset or the save failed. Never affects the test result.
std::filesystem::path SaveTestImage(std::string_view FileStem, const render::ImageRgba8& Image);

// True when `PLANA_TEST_IMAGE_DIR` names a directory. Tests whose only job is to render frames for a reviewer skip
// when it is unset: nobody would see their frames (CI sets it only in the job that uploads `test-images`).
[[nodiscard]] bool IsTestImageDirectorySet();

// Failure message for a GPU test that could not initialize while `PLANA_REQUIRE_GPU` is set: the reason plus the
// warning/error log lines recorded since the test case started (newest last, capped), so the failure explains
// itself even though the tests silence console logging.
std::string DescribeRequiredGpuFailure(std::string_view Reason);

}  // namespace plana::test

// Call when a test cannot start the GPU/Runtime it needs. Reports the test as skipped (never as passed), or
// fails it with the captured initialization errors when `PLANA_REQUIRE_GPU` demands GPU coverage.
#define PLANA_TEST_GPU_UNAVAILABLE(Reason) \
    do { \
        if (::plana::test::IsGpuRequired()) { \
            FAIL(::plana::test::DescribeRequiredGpuFailure((Reason))); \
        } \
        SKIP((Reason)); \
    } while (false)
