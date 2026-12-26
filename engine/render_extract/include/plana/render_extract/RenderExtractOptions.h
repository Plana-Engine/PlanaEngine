#pragma once

namespace plana::render_extract {

struct RenderExtractOptions {
    bool CommitMotionHistory = false;
    bool AgeDebugPrimitives = false;
    bool WaitForAssets = false;
    bool InterpolateBetweenTicks = false;
    // Nothing moved since the last frame, so the same scene can be drawn over several frames without motion smear.
    bool HoldStill = false;
};

}  // namespace plana::render_extract
