#include "ScreenshotKey.h"

#include "plana/agent/Screenshot.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

void SaveScreenshotOnKeyPress(runtime::Runtime& Engine) {
    if (!Engine.GetPlatform().ConsumeScreenshotKeyPress() || !Engine.IsGraphicsActive()) {
        return;
    }
    const core::Result<agent::SavedScreenshot> Saved = agent::SaveScreenshot(Engine, render::CaptureSource::Window);
    if (!Saved) {
        PLANA_LOG_ERROR("Screenshot: {}", Saved.error().Message);
        return;
    }
    const core::Result<void>& Copied = Saved->CopiedToClipboard;
    PLANA_LOG_INFO(
        "Saved {} ({}x{}){} -> {}",
        Saved->LogicalPath,
        Saved->Width,
        Saved->Height,
        Copied ? ", copied to clipboard" : ", clipboard copy failed: " + Copied.error().Message,
        Saved->PhysicalPath
    );
}

}  // namespace plana::cli
