#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "AgentToolParams.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"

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

}  // namespace

const core::TypeDescriptor& ReplaySaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReplaySaveParams>()
            .Field("Path", &ReplaySaveParams::Path)
            .Describe("Ends in .replay.json; empty picks capture/replays/replay_<time>.replay.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReplayPlayParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayPlayParams>()
                                                       .Field("Path", &ReplayPlayParams::Path)
                                                       .Required()
                                                       .Field("WatchLastSec", &ReplayPlayParams::WatchLastSec)
                                                       .AtLeast(0.0)
                                                       .Field("RunToEnd", &ReplayPlayParams::RunToEnd)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReplayInspectParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayInspectParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& ReplayStopParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReplayStopParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleReplayInspect(const ReplayInspectParams&) {
    return TargetRuntime.InspectReplay();
}

core::Result<core::Json> EditorCommandRegistry::HandleReplayStop(const ReplayStopParams&) {
    const bool WasActive = TargetRuntime.IsReplayActive();
    TargetRuntime.StopReplay();
    return core::Json{{"stopped", WasActive}};
}

core::Result<core::Json> EditorCommandRegistry::HandleReplaySave(const ReplaySaveParams& Params) {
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

core::Result<core::Json> EditorCommandRegistry::ReadReplay(const std::string& Path) {
    if (IsRecordingFile(Path)) {
        core::Result<core::Json> Metadata = ReadCaptureMetadata(Path);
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
    const core::Result<std::string> Text = TargetRuntime.GetVfs().ReadText(Path);
    if (!Text) {
        return core::Fail(Text.error().WithContext("replay"));
    }
    std::optional<core::Json> Parsed = core::Json::Parse(*Text);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not valid JSON", Path));
    }
    return *std::move(Parsed);
}

core::Result<core::Json> EditorCommandRegistry::HandleReplayPlay(const ReplayPlayParams& Params) {
    const std::string& Path = Params.Path;
    const bool RunToEnd = Params.RunToEnd;
    if (RunToEnd && Params.WatchLastSec.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "use either run_to_end (no watching) or watch_last_sec, not both"
        );
    }
    if (TargetRuntime.GetVfs().ResolveMountedReadPath(Path).empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "'{}' is not an existing file inside a VFS mount; pass the path replay_save returned, such as "
                "'capture/replays/<name>.replay.json'",
                Path
            )
        );
    }
    const core::Result<core::Json> Read = ReadReplay(Path);
    if (!Read) {
        return core::Fail(Read.error());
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
            if (!TargetRuntime.StepFrame()) {
                break;
            }
        }
        Response["status"] = TargetRuntime.InspectReplay();
    }
    return Response;
}

}  // namespace plana::agent
