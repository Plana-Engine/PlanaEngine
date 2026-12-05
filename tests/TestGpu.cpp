#include "TestGpu.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

#include "plana/core/Log.h"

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

}  // namespace

std::string ReadEnvironmentVar(const char* Name) {
#if defined(_WIN32)
    char* Buffer = nullptr;
    usize Length = 0;
    if (_dupenv_s(&Buffer, &Length, Name) == 0 && Buffer != nullptr) {
        std::string Result(Buffer);
        std::free(Buffer);
        return Result;
    }
    return {};
#else
    const char* Value = std::getenv(Name);
    return Value != nullptr ? std::string(Value) : std::string{};
#endif
}

namespace {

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
                std::format("[{}][{}] {}", core::Logger::LevelToString(Record.Level), Record.Category, Record.Message)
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
    const std::string Value = ReadEnvironmentVar("PLANA_REQUIRE_GPU");
    return !Value.empty() && Value != "0";
}

bool IsGoldenCaptureRequested() {
    const std::string Value = ReadEnvironmentVar("PLANA_CAPTURE_GOLDENS");
    return !Value.empty() && Value != "0";
}

std::filesystem::path GetGoldenDirectory() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

bool CaptureGoldenIfMissing(const std::filesystem::path& GoldenPath, const render::ImageRgba8& Captured) {
    if (std::filesystem::exists(GoldenPath)) {
        // The rendered frame next to its committed golden, for before / after review of rendering changes.
        (void)SaveTestImage("golden_" + GoldenPath.stem().string(), Captured);
        return false;
    }
    if (!IsGoldenCaptureRequested()) {
        FAIL(
            "Golden image missing: " << GoldenPath.string()
                                     << " (capture it on the reference PC with PLANA_CAPTURE_GOLDENS=1 and commit it)"
        );
    }
    REQUIRE(render::SavePng(GoldenPath, Captured));
    return true;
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
    const std::string Directory = ReadEnvironmentVar("PLANA_TEST_IMAGE_DIR");
    if (Directory.empty() || !Image.IsValid()) {
        return {};
    }
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    const std::filesystem::path FilePath = std::filesystem::path(Directory) / (std::string(FileStem) + ".png");
    return render::SavePng(FilePath, Image) ? FilePath : std::filesystem::path{};
}

bool IsTestImageDirectorySet() {
    return !ReadEnvironmentVar("PLANA_TEST_IMAGE_DIR").empty();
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
