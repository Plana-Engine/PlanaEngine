#include "ScreenshotKey.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

namespace {

// Local wall-clock time as yyyyMMdd_HHmmss, so screenshot names sort by when they were taken.
std::string MakeLocalTimeStamp() {
    const std::time_t Now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm Local{};
#if defined(_WIN32)
    (void)localtime_s(&Local, &Now);
#else
    (void)localtime_r(&Now, &Local);
#endif
    return std::format(
        "{:04}{:02}{:02}_{:02}{:02}{:02}",
        Local.tm_year + 1900,
        Local.tm_mon + 1,
        Local.tm_mday,
        Local.tm_hour,
        Local.tm_min,
        Local.tm_sec
    );
}

// captures/screenshot_<stamp>.png, or with _2, _3, ... when several shots land in the same second.
std::string MakeScreenshotPath(const runtime::Runtime& Engine, std::string& OutLogicalPath) {
    const std::string Stamp = MakeLocalTimeStamp();
    for (i32 Suffix = 1; Suffix < 100; ++Suffix) {
        OutLogicalPath = (Suffix == 1) ? std::format("captures/screenshot_{}.png", Stamp)
                                       : std::format("captures/screenshot_{}_{}.png", Stamp, Suffix);
        std::string Physical = Engine.GetVfs().ResolveMountedWritePath(OutLogicalPath);
        std::error_code Ec;
        if (Physical.empty() || !std::filesystem::exists(Physical, Ec)) {
            return Physical;
        }
    }
    return {};
}

}  // namespace

void SaveScreenshotOnKeyPress(runtime::Runtime& Engine) {
    if (!Engine.GetPlatform().ConsumeScreenshotKeyPress() || !Engine.IsGraphicsActive()) {
        return;
    }

    // WaitForAssets = false: the shot shows the frame as it is on screen (no forced asset loads or exposure snap).
    render::ImageRgba8 Image{};
    if (!Engine.RenderAndCaptureOffscreen(Image, false) || !Image.IsValid()) {
        PLANA_LOG_ERROR(Cli, "Failed to render the screenshot");
        return;
    }
    std::vector<u8> Png;
    if (!render::EncodePng(Image, core::ToCanonicalJsonText(Engine.BuildCaptureMetadata()), Png)) {
        PLANA_LOG_ERROR(Cli, "Failed to encode the screenshot PNG");
        return;
    }

    std::string LogicalPath;
    const std::string PhysicalPath = MakeScreenshotPath(Engine, LogicalPath);
    bool Saved = false;
    if (PhysicalPath.empty()) {
        PLANA_LOG_ERROR(Cli, "No writable 'captures' folder for the screenshot");
    } else {
        std::error_code Ec;
        std::filesystem::create_directories(std::filesystem::path(PhysicalPath).parent_path(), Ec);
        std::ofstream Out(std::filesystem::path(PhysicalPath), std::ios::binary | std::ios::trunc);
        Out.write(reinterpret_cast<const char*>(Png.data()), static_cast<std::streamsize>(Png.size()));
        Saved = Out.good();
        if (!Saved) {
            PLANA_LOG_ERROR(Cli, "Failed to write '{}'", PhysicalPath);
        }
    }

    const core::Result<void> Copied =
        Engine.GetPlatform().CopyImageToClipboard(Image.Width, Image.Height, Image.Pixels, Png);
    if (Saved) {
        PLANA_LOG_INFO(
            Cli,
            "Saved {} ({}x{}){} -> {}",
            LogicalPath,
            Image.Width,
            Image.Height,
            Copied ? ", copied to clipboard" : ", clipboard copy failed: " + Copied.error().Message,
            PhysicalPath
        );
    }
}

}  // namespace plana::cli
