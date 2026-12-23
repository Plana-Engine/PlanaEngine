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

[[nodiscard]] bool SwapCameraMarkers(runtime::Runtime& Engine, bool Shown) {
    return std::exchange(Engine.GetWorld().TryGetResource<world::DebugDrawParams>()->Cameras, Shown);
}

}  // namespace

SceneRecorder::SceneRecorder(runtime::Runtime& InRuntime)
    : TargetRuntime(InRuntime) {}

SceneRecorder::~SceneRecorder() {
    Cancel();
}

std::string SceneRecorder::GetFrameFolder() const {
    return Current.VideoPath + ".frames";
}

f32 SceneRecorder::GetProgress() const noexcept {
    return Current.FrameCount > 0u ? static_cast<f32>(FramesTaken) / static_cast<f32>(Current.FrameCount) : 0.0f;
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
    if (!Current.VideoPath.empty()) {
        std::error_code Error;
        const std::filesystem::path Folder = platform::Utf8ToPath(GetFrameFolder());
        std::filesystem::remove_all(Folder, Error);
        if (!std::filesystem::create_directories(Folder, Error)) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' cannot be created: {}", GetFrameFolder(), Error.message())
            );
        }
    }
    Phase = SceneRecorderPhase::Recording;
    FramesTaken = 0;
    JustEnded = false;
    Sheet = {};
    Stills = core::Json::MakeArray();
    WasPaused = TargetRuntime.IsSimulationPaused();
    TargetRuntime.SetSimulationPaused(false);
    ShowedCameras = SwapCameraMarkers(TargetRuntime, false);
    TargetRuntime.StartFrameRecording(
        1.0 / static_cast<f64>(Current.FramesPerSec),
        Current.View,
        [this](const render::ImageRgba8& Image) {
            TakeFrame(Image);
        }
    );
    return {};
}

void SceneRecorder::DrawStill(const render::ImageRgba8& Image, u32 Still) {
    const u32 Columns = CountColumns(Current.StillCount);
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
    // Still n of N closes the n-th of N equal parts of the time, so the last one is the last frame.
    const u32 Still = static_cast<u32>(Stills.Size());
    if (Still < Current.StillCount && FramesTaken + 1u >= (Still + 1u) * Current.FrameCount / Current.StillCount) {
        DrawStill(Image, Still);
    }
    if (!Current.VideoPath.empty()) {
        const std::filesystem::path Frame =
            platform::Utf8ToPath(std::format("{}/{:05}.png", GetFrameFolder(), FramesTaken));
        if (core::Result<void> Saved = render::SavePng(Frame, Image); !Saved) {
            StopFrames();
            End(core::Fail(std::move(Saved).error()));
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
    TargetRuntime.SetSimulationPaused(WasPaused);
    (void)SwapCameraMarkers(TargetRuntime, ShowedCameras);
}

void SceneRecorder::FinishFrames() {
    StopFrames();
    if (core::Result<void> Saved = render::SavePng(
            platform::Utf8ToPath(Current.SheetPath),
            Sheet,
            core::ToCanonicalJsonText(TargetRuntime.BuildCaptureMetadata())
        );
        !Saved) {
        End(core::Fail(std::move(Saved).error()));
        return;
    }
    if (Current.VideoPath.empty()) {
        End(core::Json::MakeObject());
        return;
    }
    if (core::Result<void> Started = StartEncoding(); !Started) {
        End(core::Fail(std::move(Started).error()));
    }
}

core::Result<void> SceneRecorder::StartEncoding() {
    Phase = SceneRecorderPhase::Encoding;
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
            "-framerate",
            std::to_string(Current.FramesPerSec),
            "-i",
            GetFrameFolder() + "/%05d.png",
            "-vf",
            "crop=trunc(iw/2)*2:trunc(ih/2)*2",
            "-c:v",
            "libx264",
            "-crf",
            "18",
            "-pix_fmt",
            "yuv420p",
            "-movflags",
            "+faststart",
            Current.VideoPath,
        },
    };
    core::Result<void> Started = Encoder->Start(Request, "");
    if (!Started) {
        return core::Fail(std::move(Started).error().WithContext("ffmpeg did not start"));
    }
    Encoder->CloseInput();
    return {};
}

void SceneRecorder::UpdateEncoding() {
    if (Phase == SceneRecorderPhase::Encoding && Encoder != nullptr) {
        std::ranges::move(Encoder->TakeErrorLines(), std::back_inserter(EncoderErrors));
        (void)Encoder->TakeOutputLines();
        if (const std::optional<i32> ExitCode = Encoder->GetExitCode(); ExitCode.has_value()) {
            std::ranges::move(Encoder->TakeErrorLines(), std::back_inserter(EncoderErrors));
            if (*ExitCode == 0) {
                End(core::Json{{"video_path", Current.VideoPath}});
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
    if (!Current.VideoPath.empty()) {
        std::error_code Error;
        std::filesystem::remove_all(platform::Utf8ToPath(GetFrameFolder()), Error);
    }
    if (Ended) {
        core::Json& Report = *Ended;
        Report["sheet_path"] = Current.SheetPath;
        Report["duration_sec"] = static_cast<f64>(FramesTaken) / static_cast<f64>(Current.FramesPerSec);
        Report["frames"] = FramesTaken;
        Report["cell_width"] = CellWidth;
        Report["cell_height"] = CellHeight;
        Report["stills"] = std::move(Stills);
        PLANA_LOG_INFO("Recorded {} frames to '{}'", FramesTaken, Report.StringOr("video_path", Current.SheetPath));
    } else {
        PLANA_LOG_WARN("Recording failed: {}", Ended.error().Message);
    }
    Result = std::move(Ended);
    Stills = core::Json::MakeArray();
    Phase = SceneRecorderPhase::Idle;
    JustEnded = true;
}

}  // namespace plana::agent
