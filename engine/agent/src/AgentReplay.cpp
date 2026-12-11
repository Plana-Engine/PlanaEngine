// Agent replay_save / replay_play / replay_inspect / replay_stop (ARCHITECTURE 3.6, Input Replay).

#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

constexpr std::string_view ReplayFileSuffix = ".replay.json";

// Local wall-clock time as yyyyMMdd_HHmmss, so replay file names sort by when they were saved.
std::string MakeLocalTimeStamp() {
    const std::time_t Now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm Local{};
#if defined(_WIN32)
    (void)localtime_s(&Local, &Now);
#else
    (void)localtime_r(&Now, &Local);
#endif
    return std::format(
        "{:04}{:02}{:02}_{:02}{:02}{:02}",
        Local.tm_year + 1900,
        Local.tm_mon + 1,
        Local.tm_mday,
        Local.tm_hour,
        Local.tm_min,
        Local.tm_sec
    );
}

// captures/replays/replay_<stamp>.replay.json, or with _2, _3, ... when several land in the same second.
std::string MakeDefaultReplayPath(const runtime::Runtime& Engine) {
    const std::string Stamp = MakeLocalTimeStamp();
    for (i32 Suffix = 1; Suffix < 100; ++Suffix) {
        std::string Logical = (Suffix == 1) ? std::format("captures/replays/replay_{}.replay.json", Stamp)
                                            : std::format("captures/replays/replay_{}_{}.replay.json", Stamp, Suffix);
        const std::string Physical = Engine.GetVfs().ResolveMountedWritePath(Logical);
        std::error_code Ec;
        if (Physical.empty() || !std::filesystem::exists(Physical, Ec)) {
            return Logical;
        }
    }
    return std::format("captures/replays/replay_{}_last.replay.json", Stamp);
}

[[nodiscard]] bool EndsWith(std::string_view Text, std::string_view Suffix) noexcept {
    return Text.size() >= Suffix.size() && Text.substr(Text.size() - Suffix.size()) == Suffix;
}

}  // namespace

core::Result<core::Json> AgentDispatcher::HandleReplay(std::string_view Action, const core::Json& Params) {
    if (Action == "inspect") {
        return TargetRuntime.InspectReplay();
    }
    if (Action == "stop") {
        const bool WasActive = TargetRuntime.IsReplayActive();
        TargetRuntime.StopReplay();
        return core::Json{{"stopped", WasActive}};
    }

    if (Action == "save") {
        const std::string Path = (Params.Contains("path") && Params["path"].IsString())
            ? *Params["path"].AsString()
            : MakeDefaultReplayPath(TargetRuntime);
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
                    "'captures/replays/<name>.replay.json' (absolute and '..' paths are rejected)",
                    Path
                )
            );
        }
        core::Result<core::Json> Built = TargetRuntime.BuildInputRecording();
        if (!Built) {
            return core::Fail(std::move(Built).error());
        }
        const core::Json Recording = *std::move(Built);
        if (core::Result<void> Written =
                TargetRuntime.GetVfs().WriteTextAtomic(Path, core::ToCanonicalJsonText(Recording));
            !Written) {
            return core::Fail(std::move(Written).error().WithContext("input recording"));
        }
        const u64 TickCount = Recording["tick_count"].AsU64().value_or(0);
        const f64 TimestepSec = Recording["fixed_timestep_sec"].AsF64().value_or(0.0);
        PLANA_LOG_INFO(Agent, "Saved {} recorded ticks to '{}'", TickCount, Path);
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

    // play
    const auto& Path = *Params["path"].AsString();
    const bool RunToEnd = Params["run_to_end"].AsBool().value_or(false);
    if (RunToEnd && Params.Contains("watch_last_sec")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "use either run_to_end (no watching) or watch_last_sec, not both"
        );
    }
    std::string Text;
    if (TargetRuntime.GetVfs().ResolveMountedReadPath(Path).empty() || !TargetRuntime.GetVfs().ReadText(Path, Text)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "'{}' is not an existing file inside a VFS mount; pass the path replay_save returned, such as "
                "'captures/replays/<name>.replay.json'",
                Path
            )
        );
    }
    std::optional<core::Json> ParsedRecording = core::Json::Parse(Text);
    if (!ParsedRecording.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not valid JSON", Path));
    }
    const core::Json& Recording = *ParsedRecording;
    const f64 WatchLastSec = RunToEnd ? 0.0 : Params["watch_last_sec"].AsF64().value_or(-1.0);
    core::Result<core::Json> Started = TargetRuntime.StartReplay(Recording, WatchLastSec);
    if (!Started) {
        return core::Fail(std::move(Started).error());
    }
    core::Json Response = *std::move(Started);
    Response["path"] = Path;
    if (RunToEnd) {
        // Catch-up runs many ticks per frame, so this many frames always reach the end.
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
