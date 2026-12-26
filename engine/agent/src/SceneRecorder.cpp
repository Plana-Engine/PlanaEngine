#include "plana/agent/SceneRecorder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iterator>
#include <string_view>
#include <system_error>
#include <utility>

#include "ImageSheet.h"
#include "Mp4Metadata.h"
#include "RecordingMetadata.h"
#include "plana/audio/AudioEngine.h"
#include "plana/audio/SoundFile.h"
#include "plana/audio/SoundSummary.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr u32 MaxCellWidth = 480;
constexpr u32 MaxColumns = 4;

[[nodiscard]] u32 CountColumns(u32 StillCount) {
    return std::min(MaxColumns, static_cast<u32>(std::ceil(std::sqrt(static_cast<f64>(StillCount)))));
}

[[nodiscard]] bool& CameraMarkers(runtime::Runtime& Engine) {
    return Engine.GetWorld().TryGetResource<world::DebugDrawParams>()->Cameras;
}

}  // namespace

SceneRecorder::SceneRecorder(runtime::Runtime& InRuntime)
    : TargetRuntime(InRuntime) {}

SceneRecorder::~SceneRecorder() {
    Cancel();
}

f32 SceneRecorder::GetProgress() const noexcept {
    return Current.FrameCount > 0u ? static_cast<f32>(FramesTaken) / static_cast<f32>(Current.FrameCount) : 0.0f;
}

f64 SceneRecorder::GetRecordedSec() const noexcept {
    return static_cast<f64>(FramesTaken) / static_cast<f64>(Current.FramesPerSec);
}

core::Result<void> SceneRecorder::Start(const SceneRecording& Asked) {
    if (Phase != SceneRecorderPhase::Idle) {
        return core::Fail(core::ErrorCode::Refused, "a recording is still running; wait until it is done");
    }
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "GPU rendering is inactive on this Runtime instance (start with --render or --window)"
        );
    }
    if (!Asked.VideoPath.empty()) {
        Ffmpeg = platform::FindExecutableOnPath("ffmpeg");
        if (Ffmpeg.empty()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                "a video needs ffmpeg, and it is not on PATH; install it, or record to a .png for the stills alone"
            );
        }
    }
    Current = Asked;
    Phase = SceneRecorderPhase::Recording;
    FramesTaken = 0;
    JustEnded = false;
    Sheet = {};
    Columns = CountColumns(Current.StillCount);
    Stills = core::Json::MakeArray();
    Metadata = std::make_unique<RecordingMetadata>(TargetRuntime, Current.FramesPerSec);
    if (Current.PlaysSimulation) {
        WasPaused = TargetRuntime.IsSimulationPaused();
        TargetRuntime.SetSimulationPaused(false);
    }
    JoiningSound = false;
    Sound = {};
    PicturePartPath = Current.VideoPath + ".picture.mp4";
    SoundPartPath = Current.VideoPath + ".sound.wav";
    TargetRuntime.GetAudioEngine().StartSampleRecording();
    ShowedCameras = std::exchange(CameraMarkers(TargetRuntime), false);
    TargetRuntime.StartFrameRecording(
        1.0 / static_cast<f64>(Current.FramesPerSec),
        Current.View,
        [this](const render::ImageRgba8& Image) {
            TakeFrame(Image);
        }
    );
    return {};
}

void SceneRecorder::Finish() {
    if (Phase == SceneRecorderPhase::Recording) {
        // The next frame is the last, and the last still.
        Current.FrameCount = FramesTaken + 1u;
        Current.StillCount = std::min(Current.StillCount, static_cast<u32>(Stills.Size()) + 1u);
    }
}

void SceneRecorder::DrawStill(const render::ImageRgba8& Image, u32 Still) {
    if (Still == 0u) {
        CellWidth = std::min(MaxCellWidth, Image.Width);
        CellHeight = std::max(1u, CellWidth * Image.Height / Image.Width);
        Sheet = MakeBlankSheet(CellWidth * Columns, CellHeight * ((Current.StillCount + Columns - 1u) / Columns));
    }
    const u32 Column = Still % Columns;
    const u32 Row = Still / Columns;
    DrawSheetCell(
        Image,
        {.Width = Image.Width, .Height = Image.Height},
        Sheet,
        {.Left = Column * CellWidth, .Top = Row * CellHeight, .Width = CellWidth, .Height = CellHeight}
    );
    Stills.PushBack({
        {"time_sec", static_cast<f64>(FramesTaken + 1u) / static_cast<f64>(Current.FramesPerSec)},
        {"column", Column},
        {"row", Row},
    });
}

void SceneRecorder::TakeFrame(const render::ImageRgba8& Image) {
    if (Phase != SceneRecorderPhase::Recording) {
        return;
    }
    Metadata->AddFrame(FramesTaken, FramesTaken + 1u == Current.FrameCount);
    // Still n of N closes the n-th of N equal parts of the time, so the last one is the last frame.
    const u32 Still = static_cast<u32>(Stills.Size());
    if (Still < Current.StillCount && FramesTaken + 1u >= (Still + 1u) * Current.FrameCount / Current.StillCount) {
        DrawStill(Image, Still);
    }
    if (!Current.VideoPath.empty()) {
        if (FramesTaken == 0u) {
            if (core::Result<void> Started = StartEncoder(Image); !Started) {
                StopFrames();
                End(core::Fail(std::move(Started).error()));
                return;
            }
        }
        if (!SendFrame(Image)) {
            // The video program is gone; UpdateEncoding tells why.
            StopFrames();
            Phase = SceneRecorderPhase::Encoding;
            return;
        }
    }
    ++FramesTaken;
    if (FramesTaken == Current.FrameCount) {
        FinishFrames();
    }
}

void SceneRecorder::StopFrames() {
    TargetRuntime.StopFrameRecording();
    SoundSamples = TargetRuntime.GetAudioEngine().TakeRecordedSamples();
    // A person who pauses or stops meanwhile has the last word.
    if (Current.PlaysSimulation && WasPaused && !TargetRuntime.IsSimulationPaused()) {
        TargetRuntime.SetSimulationPaused(true);
    }
    CameraMarkers(TargetRuntime) = ShowedCameras;
}

void SceneRecorder::FinishFrames() {
    MetadataText = core::ToCanonicalJsonText(Metadata->Build());
    StopFrames();
    if (core::Result<void> Saved = SaveSound(); !Saved) {
        End(core::Fail(std::move(Saved).error()));
        return;
    }
    // A recording finished early leaves rows empty.
    Sheet.Height = CellHeight * ((Current.StillCount + Columns - 1u) / Columns);
    Sheet.Pixels.resize(static_cast<usize>(Sheet.Width) * Sheet.Height * 4u);
    if (core::Result<void> Saved = render::SavePng(platform::Utf8ToPath(Current.SheetPath), Sheet, MetadataText);
        !Saved) {
        End(core::Fail(std::move(Saved).error()));
        return;
    }
    if (Current.VideoPath.empty()) {
        End(core::Json::MakeObject());
        return;
    }
    Phase = SceneRecorderPhase::Encoding;
    Encoder->CloseInput();
}

core::Result<void> SceneRecorder::StartEncoder(const render::ImageRgba8& First) {
    VideoWidth = First.Width;
    VideoHeight = First.Height;
    EncoderErrors.clear();
    Encoder = std::make_unique<platform::ChildProcess>();
    // H.264 in 4:2:0 plays everywhere, but takes even sizes only.
    platform::ProcessLaunchRequest Request{
        .ExecutablePath = Ffmpeg,
        .Arguments = {
            "-nostdin",
            "-v",
            "error",
            "-y",
            "-f",
            "rawvideo",
            "-pixel_format",
            "rgba",
            "-video_size",
            std::format("{}x{}", VideoWidth, VideoHeight),
            "-framerate",
            std::to_string(Current.FramesPerSec),
            "-i",
            "pipe:0",
            "-vf",
            "crop=trunc(iw/2)*2:trunc(ih/2)*2",
            "-c:v",
            "libx264",
            "-preset",
            "veryfast",
            "-crf",
            "18",
            "-pix_fmt",
            "yuv420p",
            "-movflags",
            "+faststart",
            PicturePartPath,
        },
    };
    core::Result<void> Started = Encoder->Start(Request, "");
    if (!Started) {
        return core::Fail(std::move(Started).error().WithContext("ffmpeg did not start"));
    }
    return {};
}

core::Result<void> SceneRecorder::SaveSound() {
    const u32 SampleRate = TargetRuntime.GetAudioEngine().GetSampleRate();
    std::vector<f32> Samples = std::exchange(SoundSamples, {});
    // The ticks mix the sound, so it can be one tick longer or shorter than the frames.
    Samples.resize(static_cast<usize>(std::llround(GetRecordedSec() * SampleRate)) * audio::DefaultChannels);
    Sound = audio::SummarizeSound(Samples, SampleRate).ToJson();
    if (Current.VideoPath.empty()) {
        return {};
    }
    return audio::WriteWavPcm16(platform::Utf8ToPath(SoundPartPath), Samples, audio::DefaultChannels, SampleRate);
}

core::Result<void> SceneRecorder::StartJoiningSound() {
    JoiningSound = true;
    EncoderErrors.clear();
    Encoder = std::make_unique<platform::ChildProcess>();
    const platform::ProcessLaunchRequest Request{
        .ExecutablePath = Ffmpeg,
        .Arguments = {
            "-nostdin",    "-v",   "error", "-y",   "-i",        PicturePartPath, "-i",
            SoundPartPath, "-map", "0:v",   "-map", "1:a",       "-c:v",          "copy",
            "-c:a",        "aac",  "-b:a",  "192k", "-movflags", "+faststart",    Current.VideoPath,
        },
    };
    core::Result<void> Started = Encoder->Start(Request, "");
    if (!Started) {
        return core::Fail(std::move(Started).error().WithContext("ffmpeg did not start"));
    }
    Encoder->CloseInput();
    return {};
}

void SceneRecorder::FinishVideoStep() {
    if (!JoiningSound) {
        if (core::Result<void> Started = StartJoiningSound(); !Started) {
            End(core::Fail(std::move(Started).error()));
        }
        return;
    }
    core::Result<void> Added = AppendMp4CaptureMetadata(platform::Utf8ToPath(Current.VideoPath), MetadataText);
    End(Added ? core::Result<core::Json>(core::Json{{"video_path", Current.VideoPath}})
              : core::Fail(std::move(Added).error()));
}

void SceneRecorder::RemovePartFiles() const {
    if (Current.VideoPath.empty()) {
        return;
    }
    for (const std::string& Part : {PicturePartPath, SoundPartPath}) {
        std::error_code Error;
        std::filesystem::remove(platform::Utf8ToPath(Part), Error);
    }
}

bool SceneRecorder::SendFrame(const render::ImageRgba8& Image) {
    const auto Send = [this](const render::ImageRgba8& Frame) {
        return Encoder->Write({reinterpret_cast<const char*>(Frame.Pixels.data()), Frame.Pixels.size()});
    };
    if (Image.Width == VideoWidth && Image.Height == VideoHeight) {
        return Send(Image);
    }
    // The viewport was resized; the video keeps its size.
    render::ImageRgba8 Resized = MakeBlankSheet(VideoWidth, VideoHeight);
    DrawSheetCell(
        Image,
        {.Width = Image.Width, .Height = Image.Height},
        Resized,
        {.Width = VideoWidth, .Height = VideoHeight}
    );
    return Send(Resized);
}

void SceneRecorder::UpdateEncoding() {
    if (Phase == SceneRecorderPhase::Encoding && Encoder != nullptr) {
        std::ranges::move(Encoder->TakeErrorLines(), std::back_inserter(EncoderErrors));
        Encoder->TakeOutputLines();
        if (const std::optional<i32> ExitCode = Encoder->GetExitCode(); ExitCode.has_value()) {
            std::ranges::move(Encoder->TakeErrorLines(), std::back_inserter(EncoderErrors));
            if (*ExitCode == 0) {
                FinishVideoStep();
            } else {
                End(core::Fail(
                    core::ErrorCode::IoFailed,
                    std::format(
                        "ffmpeg could not write the video: {}",
                        EncoderErrors.empty() ? std::string("no message") : EncoderErrors.back()
                    )
                ));
            }
        }
    }
}

bool SceneRecorder::Poll() {
    UpdateEncoding();
    return std::exchange(JustEnded, false);
}

void SceneRecorder::Cancel() {
    if (Phase == SceneRecorderPhase::Recording) {
        StopFrames();
    }
    if (Phase != SceneRecorderPhase::Idle) {
        End(core::Fail(core::ErrorCode::Cancelled, "the recording was stopped before its end"));
    }
}

void SceneRecorder::End(core::Result<core::Json> Ended) {
    if (Encoder != nullptr) {
        Encoder->Terminate();
        Encoder.reset();
    }
    RemovePartFiles();
    if (!Ended && !Current.VideoPath.empty()) {
        std::error_code Error;
        std::filesystem::remove(platform::Utf8ToPath(Current.VideoPath), Error);
    }
    if (Ended) {
        core::Json& Report = *Ended;
        Report["sheet_path"] = Current.SheetPath;
        Report["duration_sec"] = GetRecordedSec();
        Report["frames"] = FramesTaken;
        Report["cell_width"] = CellWidth;
        Report["cell_height"] = CellHeight;
        Report["stills"] = std::move(Stills);
        Report["sound"] = std::move(Sound);
        PLANA_LOG_INFO("Recorded {} frames to '{}'", FramesTaken, Report.StringOr("video_path", Current.SheetPath));
    } else {
        PLANA_LOG_WARN("Recording failed: {}", Ended.error().Message);
    }
    Result = std::move(Ended);
    Stills = core::Json::MakeArray();
    Metadata.reset();
    MetadataText.clear();
    Phase = SceneRecorderPhase::Idle;
    JustEnded = true;
}

}  // namespace plana::agent
