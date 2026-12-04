#pragma once

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

namespace plana::test {

// True when the `PLANA_REQUIRE_GPU` environment variable is set to anything but empty or "0". CI sets it on
// runners that have a Vulkan 1.3 ICD (Linux Lavapipe), so a GPU test that cannot initialize fails there instead
// of being skipped.
[[nodiscard]] bool IsGpuRequired();

// True when `PLANA_CAPTURE_GOLDENS` is set to anything but empty or "0": golden tests whose PNG is missing save
// the captured frame as the new golden (on the reference PC) instead of skipping.
[[nodiscard]] bool IsGoldenCaptureRequested();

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
