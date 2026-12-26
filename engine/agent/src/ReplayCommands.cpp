#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "RecordingMetadata.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] bool IsRecordingFile(std::string_view Path) {
    return Path.ends_with(".mp4") || Path.ends_with(".png");
}

constexpr std::string_view ReplayFileSuffix = ".replay.json";

std::string MakeDefaultReplayPath(const runtime::Runtime& Engine) {
    const std::string Stamp = platform::LocalTimeStampForFileName();
    for (i32 Suffix = 1; Suffix < 100; ++Suffix) {
        std::string Logical = (Suffix == 1) ? std::format("capture/replays/replay_{}.replay.json", Stamp)
                                            : std::format("capture/replays/replay_{}_{}.replay.json", Stamp, Suffix);
        const std::string Physical = Engine.GetVfs().ResolveMountedWritePath(Logical);
        std::error_code Ec;
        if (Physical.empty() || !std::filesystem::exists(Physical, Ec)) {
            return Logical;
        }
    }
    return std::format("capture/replays/replay_{}_last.replay.json", Stamp);
}

[[nodiscard]] bool EndsWith(std::string_view Text, std::string_view Suffix) noexcept {
    return Text.size() >= Suffix.size() && Text.substr(Text.size() - Suffix.size()) == Suffix;
}

core::Result<core::Json> ReadReplay(EditorCommandRegistry& Commands, const std::string& Path) {
    if (IsRecordingFile(Path)) {
        core::Result<core::Json> Metadata = ReadCaptureMetadata(Commands.GetRuntime(), Path);
        if (!Metadata) {
            return Metadata;
        }
        const core::Json& Recording = (*Metadata)["recording"];
        if (!Recording.Contains("replay")) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "'{}' holds no play to repeat: {}",
                    Path,
                    Recording.StringOr("no_replay", "it is a capture of one moment")
                )
            );
        }
        return Recording["replay"];
    }
    core::Result<core::Json> Read = Commands.GetRuntime().GetVfs().ReadJson(Path);
    if (!Read) {
        return core::Fail(std::move(Read).error().WithContext("replay"));
    }
    return Read;
}

struct ReplaySaveParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ReplaySaveParams>()
                .Field("Path", &ReplaySaveParams::Path)
                .Describe("Ends in .replay.json; empty picks capture/replays/replay_<time>.replay.json")
                .Build();
        return Descriptor;
    }
};

struct ReplayPlayParams {
    std::string Path;
    std::optional<f64> WatchLastSec;
    bool RunToEnd = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayPlayParams>()
                                                           .Field("Path", &ReplayPlayParams::Path)
                                                           .Required()
                                                           .Describe("The .replay.json, .mp4 or .png file")
                                                           .Field("WatchLastSec", &ReplayPlayParams::WatchLastSec)
                                                           .AtLeast(0.0)
                                                           .Describe("Left out: all of it; not with run_to_end")
                                                           .Field("RunToEnd", &ReplayPlayParams::RunToEnd)
                                                           .Describe("true returns once the replay has ended")
                                                           .Build();
        return Descriptor;
    }
};

struct ReplayInspectParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayInspectParams>().Build();
        return Descriptor;
    }
};

struct ReplayStopParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayStopParams>().Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleReplayInspect(EditorCommandRegistry& Commands, const ReplayInspectParams&) {
    return Commands.GetRuntime().InspectReplay();
}

core::Result<core::Json> HandleReplayStop(EditorCommandRegistry& Commands, const ReplayStopParams&) {
    const bool WasActive = Commands.GetRuntime().IsReplayActive();
    Commands.GetRuntime().StopReplay();
    return core::Json{{"stopped", WasActive}};
}

core::Result<core::Json> HandleReplaySave(EditorCommandRegistry& Commands, const ReplaySaveParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const std::string Path = Params.Path.empty() ? MakeDefaultReplayPath(TargetRuntime) : Params.Path;
    if (!EndsWith(Path, ReplayFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'path' must end in {} (got '{}')", ReplayFileSuffix, Path)
        );
    }
    if (TargetRuntime.GetVfs().ResolveMountedWritePath(Path).empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' is not inside a writable VFS mount; pass a logical path such as "
                "'capture/replays/<name>.replay.json' (absolute and '..' paths are rejected)",
                Path
            )
        );
    }
    core::Result<core::Json> Built = TargetRuntime.BuildInputRecording();
    if (!Built) {
        return core::Fail(std::move(Built).error());
    }
    const core::Json Recording = *std::move(Built);
    if (core::Result<void> Written = TargetRuntime.GetVfs().WriteTextAtomic(Path, core::ToCanonicalJsonText(Recording));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("input recording"));
    }
    const u64 TickCount = Recording["tick_count"].AsU64().value_or(0);
    const f64 TimestepSec = Recording["fixed_timestep_sec"].AsF64().value_or(0.0);
    PLANA_LOG_INFO("Saved {} recorded ticks to '{}'", TickCount, Path);
    return core::Json{
        {"path", Path},
        {"scene_path", Recording["scene_path"]},
        {"start_tick", Recording["start_tick"]},
        {"tick_count", TickCount},
        {"duration_sec", static_cast<f64>(TickCount) * TimestepSec},
        {"end_state_hash", Recording["end_state_hash"]},
        {"unrepeated_changes", Recording["unrepeated_changes"]},
        {"truncated", Recording["truncated"].AsBool().value_or(false)},
    };
}

core::Result<core::Json> HandleReplayPlay(EditorCommandRegistry& Commands, const ReplayPlayParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const std::string& Path = Params.Path;
    const bool RunToEnd = Params.RunToEnd;
    if (RunToEnd && Params.WatchLastSec.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "use either run_to_end (no watching) or watch_last_sec, not both"
        );
    }
    if (TargetRuntime.GetVfs().MountedLooseFilePath(Path).empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "'{}' is not an existing file inside a VFS mount; pass the path replay_save returned, such as "
                "'capture/replays/<name>.replay.json'",
                Path
            )
        );
    }
    const core::Result<core::Json> Read = ReadReplay(Commands, Path);
    if (!Read) {
        return core::Fail(Read.error());
    }
    if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::OpeningAnotherScene); !Kept) {
        return core::Fail(std::move(Kept).error());
    }
    const core::Json& Recording = *Read;
    const f64 WatchLastSec = RunToEnd ? 0.0 : Params.WatchLastSec.value_or(-1.0);
    core::Result<core::Json> Started = TargetRuntime.StartReplay(Recording, WatchLastSec);
    if (!Started) {
        return core::Fail(std::move(Started).error());
    }
    core::Json Response = *std::move(Started);
    Response["path"] = Path;
    if (RunToEnd) {
        const u64 MaxFrames = Response["tick_count"].AsU64().value_or(0) + 2u;
        for (u64 Frame = 0; Frame < MaxFrames && TargetRuntime.IsReplayActive(); ++Frame) {
            core::Result<runtime::FrameEnd> Ended = Commands.StepFrame();
            if (!Ended) {
                return core::Fail(std::move(Ended).error().WithContext("replay"));
            }
            if (*Ended == runtime::FrameEnd::Quit) {
                break;
            }
        }
        Response["status"] = TargetRuntime.InspectReplay();
    }
    return Response;
}

}  // namespace

std::vector<EditorCommand> ListReplayCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleReplaySave>(
            "replay_save",
            "Save the input the engine recorded since the scene last started (load, reload or replay; "
            "up to an hour) as a .replay.json file, with the start state (scene with its unsaved "
            "changes, tuning) and the current simulation state hash as the expected end. Use it when "
            "the person says something just looked wrong, then replay_play it to see it again. "
            "'path' is a logical path ending in .replay.json (default "
            "capture/replays/replay_<time>.replay.json)"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleReplayPlay>(
            "replay_play",
            "Replay a .replay.json file or the play inside a recording (.mp4 or .png of render_record or the "
            "Editor's record button; sim_rewind with a time_sec of capture_read then shows any moment of it "
            "with every entity's state): restore its start state (unsaved scene edits as in "
            "scene_reload) and feed its recorded input tick by tick instead of live input. "
            "watch_last_sec: run everything before the last N seconds fast and play those at the play "
            "speed (default: play all). run_to_end: run the whole replay inside this call (no "
            "watching) and return the result. At the end the simulation pauses on the last recorded "
            "tick; replay_inspect says whether the state matches the recording (same build and "
            "platform only)"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleReplayInspect>(
            "replay_inspect",
            "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
            "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
            "changes a replay would not repeat)"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleReplayStop>(
            "replay_stop",
            "Stop a running replay; live input drives the game again from the current state"
        ),
    };
}

}  // namespace plana::agent
