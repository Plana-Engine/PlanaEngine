#include "plana/agent/Screenshot.h"

#include <filesystem>
#include <format>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

[[nodiscard]] std::string MakeScreenshotPath(const runtime::Runtime& Engine, std::string& OutLogicalPath) {
    const std::string Stamp = platform::LocalTimeStampForFileName();
    for (u32 Suffix = 1; Suffix < 100u; ++Suffix) {
        OutLogicalPath = (Suffix == 1u) ? std::format("capture/screenshot_{}.png", Stamp)
                                        : std::format("capture/screenshot_{}_{}.png", Stamp, Suffix);
        std::string Physical = Engine.GetVfs().ResolveMountedWritePath(OutLogicalPath);
        std::error_code Error;
        if (Physical.empty() || !std::filesystem::exists(platform::Utf8ToPath(Physical), Error)) {
            return Physical;
        }
    }
    return {};
}

}  // namespace

core::Result<SavedScreenshot> SaveScreenshot(runtime::Runtime& Engine, render::CaptureSource Source) {
    render::ImageRgba8 Image{};
    if (core::Result<void> Captured = Engine.RenderAndCaptureOffscreen(Image, false, Source); !Captured) {
        return core::Fail(std::move(Captured).error().WithContext("the screenshot was not rendered"));
    }
    const core::Result<std::vector<u8>> Png =
        render::EncodePng(Image, core::ToCanonicalJsonText(Engine.BuildCaptureMetadata()));
    if (!Png) {
        return core::Fail(Png.error());
    }
    // Copied first: a capture folder that cannot be written still leaves the image to paste.
    SavedScreenshot Saved{
        .Width = Image.Width,
        .Height = Image.Height,
        .CopiedToClipboard = Engine.GetPlatform().CopyImageToClipboard(Image.Width, Image.Height, Image.Pixels, *Png),
    };
    Saved.PhysicalPath = MakeScreenshotPath(Engine, Saved.LogicalPath);
    if (Saved.PhysicalPath.empty()) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            "the capture folder is not writable, or already holds 99 screenshots of this second"
        );
    }
    const std::filesystem::path File = platform::Utf8ToPath(Saved.PhysicalPath);
    std::error_code Error;
    std::filesystem::create_directories(File.parent_path(), Error);
    if (core::Result<void> Written = platform::WriteFileAtomic(File, *Png); !Written) {
        return core::Fail(std::move(Written).error());
    }
    return Saved;
}

}  // namespace plana::agent
