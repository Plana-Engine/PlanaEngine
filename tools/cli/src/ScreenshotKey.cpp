#include "ScreenshotKey.h"

#include <format>

#include "plana/agent/Screenshot.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

std::optional<core::Result<std::string>> SaveScreenshotOnKeyPress(runtime::Runtime& Engine) {
    if (!Engine.GetPlatform().ConsumeScreenshotKeyPress() || !Engine.IsGraphicsActive()) {
        return std::nullopt;
    }
    const core::Result<agent::SavedScreenshot> Saved = agent::SaveScreenshot(Engine, render::CaptureSource::Window);
    if (!Saved) {
        PLANA_LOG_ERROR("Screenshot: {}", Saved.error().Message);
        return core::Fail(Saved.error());
    }
    const core::Result<void>& Copied = Saved->CopiedToClipboard;
    std::string Text = std::format(
        "Saved {} ({}x{}){}",
        Saved->LogicalPath,
        Saved->Width,
        Saved->Height,
        Copied ? ", copied to clipboard" : ", clipboard copy failed: " + Copied.error().Message
    );
    PLANA_LOG_INFO("{} -> {}", Text, Saved->PhysicalPath);
    return Text;
}

}  // namespace plana::cli
