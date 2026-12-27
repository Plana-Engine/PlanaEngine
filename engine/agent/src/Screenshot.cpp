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

struct ScreenshotPath {
    std::string Logical;
    std::string Physical;
};

[[nodiscard]] core::Result<ScreenshotPath> MakeScreenshotPath(const runtime::Runtime& Engine) {
    const std::string Stamp = platform::LocalTimeStampForFileName();
    for (u32 Suffix = 1; Suffix < 100u; ++Suffix) {
        const std::string Logical = (Suffix == 1u) ? std::format("capture/screenshot_{}.png", Stamp)
                                                   : std::format("capture/screenshot_{}_{}.png", Stamp, Suffix);
        const std::string Physical = Engine.GetVfs().ResolveMountedWritePath(Logical);
        if (Physical.empty()) {
            return core::Fail(core::ErrorCode::IoFailed, "the capture folder is not writable");
        }
        std::error_code Error;
        if (!std::filesystem::exists(platform::Utf8ToPath(Physical), Error)) {
            return ScreenshotPath{.Logical = Logical, .Physical = Physical};
        }
    }
    return core::Fail(core::ErrorCode::IoFailed, "the capture folder already holds 99 screenshots of this second");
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
    core::Result<ScreenshotPath> Path = MakeScreenshotPath(Engine);
    if (!Path) {
        return core::Fail(std::move(Path).error());
    }
    Saved.LogicalPath = std::move(Path->Logical);
    Saved.PhysicalPath = std::move(Path->Physical);
    const std::filesystem::path File = platform::Utf8ToPath(Saved.PhysicalPath);
    std::error_code Error;
    std::filesystem::create_directories(File.parent_path(), Error);
    if (core::Result<void> Written = platform::WriteFileAtomic(File, *Png); !Written) {
        return core::Fail(std::move(Written).error());
    }
    return Saved;
}

}  // namespace plana::agent
