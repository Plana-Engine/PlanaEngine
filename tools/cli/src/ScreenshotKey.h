#pragma once

namespace plana::runtime {
class Runtime;
}

namespace plana::cli {

// PrintScreen in a window (plain or DevTools): when the key was pressed since the last call, renders the current
// view offscreen, saves it as captures/screenshot_<local time>.png with capture metadata (agent capture.read /
// capture.restore) and copies it to the OS clipboard. Called from a Runtime frame boundary hook.
void SaveScreenshotOnKeyPress(runtime::Runtime& Engine);

}  // namespace plana::cli
