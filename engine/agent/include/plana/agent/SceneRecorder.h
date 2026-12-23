#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"
#include "plana/render/GoldenImage.h"
#include "plana/world/Components.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

enum class SceneRecorderPhase : u8 {
    Idle,
    Recording,
    Encoding,
};

struct SceneRecording {
    // Where the sheet of stills goes, and the video when one is wanted; both are physical paths.
    std::string SheetPath;
    std::string VideoPath;
    u32 FramesPerSec = 30;
    u32 FrameCount = 0;
    u32 StillCount = 8;
    std::optional<world::TransformComponent> View;
};

// Records a few seconds of what the viewport shows: stills spread over the time on one sheet, and a video through
// ffmpeg. The frames of the running engine drive it, so the same recorder serves a call that waits and one that does
// not.
class SceneRecorder {
public:
    explicit SceneRecorder(runtime::Runtime& InRuntime);
    ~SceneRecorder();

    SceneRecorder(const SceneRecorder&) = delete;
    SceneRecorder& operator=(const SceneRecorder&) = delete;

    [[nodiscard]] core::Result<void> Start(const SceneRecording& Asked);
    // Takes the video program's end; the frames come by themselves.
    void UpdateEncoding();
    // UpdateEncoding, and true once when a recording has ended, well or not.
    [[nodiscard]] bool Poll();
    void Cancel();

    [[nodiscard]] SceneRecorderPhase GetPhase() const noexcept {
        return Phase;
    }
    [[nodiscard]] f32 GetProgress() const noexcept;
    // How the last recording ended.
    [[nodiscard]] const core::Result<core::Json>& GetResult() const noexcept {
        return Result;
    }

private:
    void TakeFrame(const render::ImageRgba8& Image);
    void FinishFrames();
    void StopFrames();
    void End(core::Result<core::Json> Ended);
    [[nodiscard]] core::Result<void> StartEncoding();
    [[nodiscard]] std::string GetFrameFolder() const;
    void DrawStill(const render::ImageRgba8& Image, u32 Still);

    runtime::Runtime& TargetRuntime;
    SceneRecording Current;
    SceneRecorderPhase Phase = SceneRecorderPhase::Idle;
    u32 FramesTaken = 0;
    bool WasPaused = false;
    bool ShowedCameras = false;
    bool JustEnded = false;
    render::ImageRgba8 Sheet;
    u32 CellWidth = 0;
    u32 CellHeight = 0;
    std::string Ffmpeg;
    std::unique_ptr<platform::ChildProcess> Encoder;
    std::vector<std::string> EncoderErrors;
    core::Json Stills = core::Json::MakeArray();
    core::Result<core::Json> Result = core::Json{};
};

}  // namespace plana::agent
