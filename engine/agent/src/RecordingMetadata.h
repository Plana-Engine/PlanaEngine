#pragma once

#include <map>
#include <optional>
#include <string>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

// What happened while a recording ran, for finding a bug from the video alone. The metadata is that of a capture of
// the last frame, with a `recording` part: moments every tenth of a second, the input, the log and the replay.
class RecordingMetadata {
public:
    RecordingMetadata(runtime::Runtime& InRuntime, u32 InFramesPerSec);

    // Frame counts from 0; Last is the one the recording ends with.
    void AddFrame(u32 Frame, bool Last);
    [[nodiscard]] core::Json Build();

private:
    struct EntityPlace {
        core::WorldPosition64 Position;
        core::Quat Rotation;
    };

    void AddLog(f64 AtSec);
    [[nodiscard]] core::Json DescribeInput() const;
    void AddEntities(core::Json& Moment);

    runtime::Runtime& TargetRuntime;
    core::Json LastFrame;
    core::Json Moments = core::Json::MakeArray();
    core::Json Log = core::Json::MakeArray();
    std::map<core::Uuid, EntityPlace> Places;
    u64 LastLogSequence = 0;
    u64 LogLinesLeftOut = 0;
    u32 FramesPerSec = 0;
    u32 Frames = 0;
};

// What an image or video the engine saved says about itself; for a recording, as SelectRecordedMoment gives it.
[[nodiscard]] core::Result<core::Json> ReadCaptureMetadata(
    const runtime::Runtime& Engine,
    const std::string& Path,
    std::optional<f64> AtSec = std::nullopt
);
// The metadata as it was AtSec into the recording: the camera, game time and frame times of the nearest moment, and
// where every entity that moves during the recording was.
[[nodiscard]] core::Result<core::Json> SelectRecordedMoment(core::Json Metadata, f64 AtSec);
// Leaves out what is too long to read: the moments and the replay.
void ShortenRecording(core::Json& Metadata);

}  // namespace plana::agent
