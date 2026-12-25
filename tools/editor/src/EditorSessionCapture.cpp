#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "EditorSessionState.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/agent/Screenshot.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

// "campfire" of "engine://particles/campfire.particle.json"; "scene" while nothing is loaded.
[[nodiscard]] std::string RecordingName(std::string_view LoadedPath) {
    const std::string_view File = LoadedPath.substr(LoadedPath.find_last_of('/') + 1u);
    const std::string_view Name = File.substr(0, File.find('.'));
    return Name.empty() ? "scene" : std::string(Name);
}

}  // namespace

void EditorSession::ImplState::CaptureIfAsked() {
    if (!std::exchange(CaptureAsked, false)) {
        return;
    }
    const core::Result<agent::SavedScreenshot> Saved =
        agent::SaveScreenshot(*Editor.RuntimePtr, render::CaptureSource::Viewport);
    if (!Saved) {
        Editor.StatusBanner = Editor.Translate("editor.status.capture_failed", {{"reason", Saved.error().Message}});
        PLANA_LOG_ERROR("Capture failed: {}", Saved.error().Message);
        return;
    }
    Editor.StatusBanner = Editor.Translate(
        Saved->CopiedToClipboard ? "editor.status.captured_and_copied" : "editor.status.captured",
        {{"width", Saved->Width}, {"height", Saved->Height}, {"file", Saved->PhysicalPath}}
    );
    PLANA_LOG_INFO("Captured {}x{}: {}", Saved->Width, Saved->Height, Saved->PhysicalPath);
}

bool EditorSession::ImplState::IsRecording() {
    return Editor.Commands->GetRecorder().GetPhase() == agent::SceneRecorderPhase::Recording;
}

void EditorSession::ImplState::ToggleRecording() {
    if (IsRecording()) {
        Editor.Commands->GetRecorder().Finish();
        Editor.StatusBanner = Editor.Translate("editor.status.saving_recording");
        return;
    }
    agent::SceneRecording Wanted;
    Wanted.FrameCount = agent::MaxRecordingSec * Wanted.FramesPerSec;
    Wanted.StillCount = agent::MaxRecordingSec;
    Wanted.PlaysSimulation = false;
    StartRecording(std::move(Wanted));
}

void EditorSession::ImplState::StartRecording(agent::SceneRecording Wanted) {
    // A name of its own each time, so an earlier recording stays to compare with.
    const bool Video = !platform::FindExecutableOnPath("ffmpeg").empty();
    const std::string Path = std::format(
        "capture/{}_{}.{}",
        RecordingName(Editor.RuntimePtr->GetLoadedScenePath()),
        platform::LocalTimeStampForFileName(),
        Video ? "mp4" : "png"
    );
    const core::Result<void> Started = Editor.Commands->StartRecording(Path, std::move(Wanted));
    if (!Started) {
        Editor.StatusBanner = Editor.Translate("editor.status.recording_failed", {{"reason", Started.error().Message}});
    } else if (Video) {
        Editor.StatusBanner.clear();
    } else {
        Editor.StatusBanner = Editor.Translate("editor.status.recording_pictures");
    }
}

void EditorSession::ImplState::UpdateRecording() {
    agent::SceneRecorder& Recorder = Editor.Commands->GetRecorder();
    if (!Recorder.Poll()) {
        return;
    }
    if (const core::Result<core::Json>& Done = Recorder.GetResult(); !Done) {
        Editor.StatusBanner = Editor.Translate("editor.status.recording_failed", {{"reason", Done.error().Message}});
    } else {
        const std::string Sheet = Done->StringOr("sheet_path");
        Editor.StatusBanner =
            Editor.Translate("editor.status.recorded", {{"file", Done->StringOr("video_path", Sheet)}});
    }
}

}  // namespace plana::editor
