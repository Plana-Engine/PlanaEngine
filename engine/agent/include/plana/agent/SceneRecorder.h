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

class RecordingMetadata;

enum class SceneRecorderPhase : u8 {
    Idle,
    Recording,
    Encoding,
};

inline constexpr u32 MaxRecordingSec = 30;

struct SceneRecording {
    // Where the sheet of stills goes, and the video when one is wanted; both are physical paths.
    std::string SheetPath;
    std::string VideoPath;
    u32 FramesPerSec = 30;
    u32 FrameCount = 0;
    u32 StillCount = 8;
    // Run the simulation for the recording and pause it again after; otherwise it stays as it is, playing or paused.
    bool PlaysSimulation = true;
    std::optional<world::TransformComponent> View;
};

// Records a few seconds of what the viewport shows and the game sounds like: stills spread over the time on one sheet,
// the sound in numbers, and a video with both through ffmpeg. The frames of the running engine drive it, so the same
// recorder serves a call that waits and one that does not.
class SceneRecorder {
public:
    explicit SceneRecorder(runtime::Runtime& InRuntime);
    ~SceneRecorder();

    SceneRecorder(const SceneRecorder&) = delete;
    SceneRecorder& operator=(const SceneRecorder&) = delete;

    [[nodiscard]] core::Result<void> Start(const SceneRecording& Asked);
    // Ends the recording with the next frame and keeps what it has.
    void Finish();
    // Takes the video program's end; the frames come by themselves.
    void UpdateEncoding();
    // UpdateEncoding, and true once when a recording has ended, well or not.
    [[nodiscard]] bool Poll();
    void Cancel();

    [[nodiscard]] SceneRecorderPhase GetPhase() const noexcept {
        return Phase;
    }
    [[nodiscard]] f32 GetProgress() const noexcept;
    [[nodiscard]] f64 GetRecordedSec() const noexcept;
    // How the last recording ended.
    [[nodiscard]] const core::Result<core::Json>& GetResult() const noexcept {
        return Result;
    }

private:
    void TakeFrame(const render::ImageRgba8& Image);
    void FinishFrames();
    void StopFrames();
    void End(core::Result<core::Json> Ended);
    // The video program takes the frames as they come. It starts with the first one, whose size the video has.
    [[nodiscard]] core::Result<void> StartEncoder(const render::ImageRgba8& First);
    // Takes the sound of the recorded time, exactly as long as the frames.
    [[nodiscard]] core::Result<void> SaveSound();
    // The sound is complete only after the last frame, so a second run of the video program joins the two.
    [[nodiscard]] core::Result<void> StartJoiningSound();
    void FinishVideoStep();
    void RemovePartFiles() const;
    [[nodiscard]] bool SendFrame(const render::ImageRgba8& Image);
    void DrawStill(const render::ImageRgba8& Image, u32 Still);

    runtime::Runtime& TargetRuntime;
    SceneRecording Current;
    SceneRecorderPhase Phase = SceneRecorderPhase::Idle;
    u32 FramesTaken = 0;
    bool WasPaused = false;
    bool ShowedCameras = false;
    bool JustEnded = false;
    render::ImageRgba8 Sheet;
    u32 Columns = 1;
    u32 CellWidth = 0;
    u32 CellHeight = 0;
    std::string Ffmpeg;
    std::unique_ptr<platform::ChildProcess> Encoder;
    u32 VideoWidth = 0;
    u32 VideoHeight = 0;
    std::vector<std::string> EncoderErrors;
    std::string PicturePartPath;
    std::string SoundPartPath;
    bool JoiningSound = false;
    std::vector<f32> SoundSamples;
    core::Json Sound;
    std::unique_ptr<RecordingMetadata> Metadata;
    std::string MetadataText;
    core::Json Stills = core::Json::MakeArray();
    core::Result<core::Json> Result = core::Json{};
};

}  // namespace plana::agent
