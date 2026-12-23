#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/render/Renderer.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

struct SavedScreenshot {
    std::string LogicalPath;
    std::string PhysicalPath;
    u32 Width = 0;
    u32 Height = 0;
    core::Result<void> CopiedToClipboard;
};

// Saves what is on screen to capture/screenshot_<time>.png and copies it to the clipboard. It draws a frame of its own,
// so call it between frames.
[[nodiscard]] core::Result<SavedScreenshot> SaveScreenshot(runtime::Runtime& Engine, render::CaptureSource Source);

}  // namespace plana::agent
