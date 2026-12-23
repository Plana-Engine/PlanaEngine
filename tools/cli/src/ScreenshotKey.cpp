#include "ScreenshotKey.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

namespace {

std::string MakeScreenshotPath(const runtime::Runtime& Engine, std::string& OutLogicalPath) {
    const std::string Stamp = platform::LocalTimeStampForFileName();
    for (i32 Suffix = 1; Suffix < 100; ++Suffix) {
        OutLogicalPath = (Suffix == 1) ? std::format("capture/screenshot_{}.png", Stamp)
                                       : std::format("capture/screenshot_{}_{}.png", Stamp, Suffix);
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

    render::ImageRgba8 Image{};
    if (!Engine.RenderAndCaptureOffscreen(Image, false) || !Image.IsValid()) {
        PLANA_LOG_ERROR("Failed to render the screenshot");
        return;
    }
    const core::Result<std::vector<u8>> Png =
        render::EncodePng(Image, core::ToCanonicalJsonText(Engine.BuildCaptureMetadata()));
    if (!Png) {
        PLANA_LOG_ERROR("Screenshot: {}", Png.error().Message);
        return;
    }

    std::string LogicalPath;
    const std::string PhysicalPath = MakeScreenshotPath(Engine, LogicalPath);
    bool Saved = false;
    if (PhysicalPath.empty()) {
        PLANA_LOG_ERROR("The capture folder is not writable, or already holds 99 screenshots of this second");
    } else {
        std::error_code Ec;
        std::filesystem::create_directories(std::filesystem::path(PhysicalPath).parent_path(), Ec);
        std::ofstream Out(std::filesystem::path(PhysicalPath), std::ios::binary | std::ios::trunc);
        Out.write(reinterpret_cast<const char*>(Png->data()), static_cast<std::streamsize>(Png->size()));
        Saved = Out.good();
        if (!Saved) {
            PLANA_LOG_ERROR("Failed to write '{}'", PhysicalPath);
        }
    }

    const core::Result<void> Copied =
        Engine.GetPlatform().CopyImageToClipboard(Image.Width, Image.Height, Image.Pixels, *Png);
    if (Saved) {
        PLANA_LOG_INFO(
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
