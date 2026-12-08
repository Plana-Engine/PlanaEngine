#include "TestGpu.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>

#include "plana/core/Log.h"
#include "plana/platform/Process.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/EngineTuningStore.h"

namespace plana::test {
namespace {

constexpr usize MaxCapturedLogLines = 32;

struct CapturedLog {
    std::mutex Mutex;
    std::deque<std::string> Lines;
};

CapturedLog& GetCapturedLog() {
    static CapturedLog Log;
    return Log;
}

// Records warnings and errors of the running test case. The sink is added per test case (not once per run)
// because tests may call `Logger::ClearSinks()`.
class LogCaptureListener final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testCaseStarting(const Catch::TestCaseInfo& /*TestInfo*/) override {
        CapturedLog& Log = GetCapturedLog();
        {
            std::scoped_lock Lock(Log.Mutex);
            Log.Lines.clear();
        }
        SinkId = core::Logger::AddSink([](const core::LogRecord& Record) {
            if (Record.Level < core::LogLevel::Warn) {
                return;
            }
            CapturedLog& Target = GetCapturedLog();
            std::scoped_lock Lock(Target.Mutex);
            Target.Lines.push_back(
                std::format(
                    "[{}][{}] {}",
                    core::Logger::LevelToString(Record.Level),
                    core::Logger::CategoryToString(Record.Category),
                    Record.Message
                )
            );
            if (Target.Lines.size() > MaxCapturedLogLines) {
                Target.Lines.pop_front();
            }
        });
    }

    void testCaseEnded(const Catch::TestCaseStats& /*TestStats*/) override {
        core::Logger::RemoveSink(SinkId);
        SinkId = 0;
    }

private:
    u64 SinkId = 0;
};

}  // namespace

CATCH_REGISTER_LISTENER(LogCaptureListener)

bool IsGpuRequired() {
    const std::string Value = platform::ReadEnvironmentVariable("PLANA_REQUIRE_GPU");
    return !Value.empty() && Value != "0";
}

bool IsGoldenCaptureRequested() {
    const std::string Value = platform::ReadEnvironmentVariable("PLANA_CAPTURE_GOLDENS");
    return !Value.empty() && Value != "0";
}

std::filesystem::path GetGoldenDirectory() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

void TurnOffAntiAliasingForGolden(runtime::Runtime& Engine) {
    Engine.GetEngineTuning().EditEngineParams([](world::EngineTuningParams& Params) {
        Params.AntiAliasing = world::TuningAntiAliasingMode::None;
    });
}

render::GoldenDiffThresholds GetGoldenThresholds(bool SoftwareRasterizer) {
    render::GoldenDiffThresholds Thresholds{};
    // Measured on Lavapipe: anti-aliasing-off frames are bit-identical run to run in one build; a debug build against
    // the release-made goldens differs by up to RMSE 0.0018 / SSIM 0.99996 (the two builds round floats differently).
    Thresholds.MaxRmse = SoftwareRasterizer ? 0.004 : 0.03;
    Thresholds.MinSsim = SoftwareRasterizer ? 0.999 : 0.94;
    return Thresholds;
}

void CheckGoldenImage(std::string_view GoldenFileName, const render::ImageRgba8& Captured, bool SoftwareRasterizer) {
    const std::filesystem::path GoldenPath = GetGoldenDirectory() / GoldenFileName;
    const std::string Stem = GoldenPath.stem().string();
    if (!std::filesystem::exists(GoldenPath)) {
        if (IsGoldenCaptureRequested() && SoftwareRasterizer) {
            REQUIRE(render::SavePng(GoldenPath, Captured));
            return;
        }
        // CI uploads this frame (test-images artifact, base64 in the log too) so a new golden is taken from a
        // Lavapipe run.
        const std::filesystem::path SavedFrame = SaveTestImage("missing_golden_" + Stem, Captured);
        FAIL_CHECK(
            "Golden image missing: " << GoldenPath.string() << " (commit the Lavapipe frame CI saved as missing_golden_"
                                     << Stem << ".png, or set PLANA_CAPTURE_GOLDENS=1 on a Lavapipe device"
                                     << (SavedFrame.empty() ? std::string() : "; saved here: " + SavedFrame.string())
                                     << ")"
        );
        return;
    }
    // The rendered frame next to its committed golden, for before / after review of rendering changes.
    (void)SaveTestImage("golden_" + Stem, Captured);
    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath, Expected));
    const render::GoldenDiffThresholds Thresholds = GetGoldenThresholds(SoftwareRasterizer);
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO(
        GoldenFileName << (SoftwareRasterizer ? " (Lavapipe)" : " (hardware GPU)") << " RMSE=" << Diff.Rmse
                       << " SSIM=" << Diff.Ssim << " max channel delta=" << static_cast<u32>(Diff.MaxChannelDelta)
                       << " differing pixels=" << Diff.DifferingPixelRatio
    );
    CHECK(Diff.Passed);
}

double MeanLuma(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1) {
    double Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = Y0; Y < Y1; ++Y) {
        for (u32 X = X0; X < X1; ++X) {
            const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
            Sum += (0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
                (0.0722 * Image.Pixels[Index + 2u]);
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / (255.0 * static_cast<double>(Count))) : 0.0;
}

bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName) {
    const nlohmann::json GraphJson = TargetRenderer.GetLastRenderGraph().Inspect();
    if (!GraphJson.contains("scheduled_passes")) {
        return false;
    }
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"].get<std::string>() == PassName) {
            return true;
        }
    }
    return false;
}

double MeanAbsoluteDifference(const render::ImageRgba8& Left, const render::ImageRgba8& Right) {
    REQUIRE_FALSE(Left.Pixels.empty());
    REQUIRE(Left.Width == Right.Width);
    REQUIRE(Left.Height == Right.Height);
    REQUIRE(Left.Pixels.size() == Right.Pixels.size());
    u64 Sum = 0;
    u64 ChannelCount = 0;
    for (usize Index = 0; Index < Left.Pixels.size(); ++Index) {
        if ((Index % 4u) == 3u) {
            continue;
        }
        Sum += static_cast<u64>(std::abs(static_cast<i32>(Left.Pixels[Index]) - static_cast<i32>(Right.Pixels[Index])));
        ++ChannelCount;
    }
    return static_cast<double>(Sum) / (255.0 * static_cast<double>(ChannelCount));
}

std::filesystem::path SaveTestImage(std::string_view FileStem, const render::ImageRgba8& Image) {
    const std::string Directory = platform::ReadEnvironmentVariable("PLANA_TEST_IMAGE_DIR");
    if (Directory.empty() || !Image.IsValid()) {
        return {};
    }
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    const std::filesystem::path FilePath = std::filesystem::path(Directory) / (std::string(FileStem) + ".png");
    return render::SavePng(FilePath, Image) ? FilePath : std::filesystem::path{};
}

bool IsTestImageDirectorySet() {
    return !platform::ReadEnvironmentVariable("PLANA_TEST_IMAGE_DIR").empty();
}

std::string DescribeRequiredGpuFailure(std::string_view Reason) {
    std::string Result = "PLANA_REQUIRE_GPU is set but GPU initialization failed: ";
    Result += Reason;
    Result += "\nRecent warnings/errors:\n";
    CapturedLog& Log = GetCapturedLog();
    std::scoped_lock Lock(Log.Mutex);
    if (Log.Lines.empty()) {
        Result += "  (none captured)\n";
        return Result;
    }
    for (const std::string& Line : Log.Lines) {
        Result += "  ";
        Result += Line;
        Result += "\n";
    }
    return Result;
}

}  // namespace plana::test
