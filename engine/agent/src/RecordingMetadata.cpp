#include "RecordingMetadata.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "CommandTargets.h"
#include "Mp4Metadata.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr u32 MomentsPerSec = 10;
constexpr usize MaxLogLines = 200;
constexpr usize MaxEntitiesInMoment = 256;
constexpr f64 MovedM = 1e-4;
constexpr f32 SameRotationDot = 0.999999f;

// What of the capture metadata changes from frame to frame.
constexpr std::array<std::string_view, 8> MomentKeys{
    "scene",
    "frame",
    "sim_tick",
    "sim_paused",
    "time_sec",
    "drawn_camera",
    "camera",
    "sequences",
};

}  // namespace

RecordingMetadata::RecordingMetadata(runtime::Runtime& InRuntime, u32 InFramesPerSec)
    : TargetRuntime(InRuntime)
    , LastLogSequence(InRuntime.GetLogHistory().GetLastSequence())
    , FramesPerSec(InFramesPerSec) {}

void RecordingMetadata::AddFrame(u32 Frame, bool Last) {
    const f64 AtSec = static_cast<f64>(Frame) / static_cast<f64>(FramesPerSec);
    Frames = Frame + 1u;
    AddLog(AtSec);
    if (!Last && Frame % std::max(1u, FramesPerSec / MomentsPerSec) != 0u) {
        return;
    }
    LastFrame = TargetRuntime.BuildCaptureMetadata();
    const runtime::RuntimeStats& Stats = TargetRuntime.GetStats();
    core::Json Moment{
        {"at_sec", AtSec},
        {"frame_ms", Stats.LastFrameTimeMs},
        {"tick_ms", Stats.LastTickTimeMs},
    };
    for (const std::string_view Key : MomentKeys) {
        Moment[Key] = LastFrame[Key];
    }
    AddEntities(Moment);
    Moments.PushBack(std::move(Moment));
}

void RecordingMetadata::AddLog(f64 AtSec) {
    const core::LogHistory& History = TargetRuntime.GetLogHistory();
    if (History.GetLastSequence() == LastLogSequence) {
        return;
    }
    const core::LogHistoryReadResult Read =
        History.Read(LastLogSequence, core::LogLevel::Info, core::LogHistory::DefaultCapacity);
    LastLogSequence = Read.LastSequence;
    LogLinesLeftOut += Read.DroppedCount;
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        if (Log.Size() == MaxLogLines) {
            ++LogLinesLeftOut;
            continue;
        }
        core::Json Line{
            {"at_sec", AtSec},
            {"level", std::string(core::Logger::LevelToString(Entry.Level))},
            {"category", std::string(core::Logger::CategoryToString(Entry.Category))},
            {"message", Entry.Message},
        };
        if (!Entry.SystemName.empty()) {
            Line["system"] = Entry.SystemName;
            Line["tick"] = Entry.SimTick;
        }
        Log.PushBack(std::move(Line));
    }
}

// The first moment has every entity without a parent, a later one those that moved or appeared since.
void RecordingMetadata::AddEntities(core::Json& Moment) {
    const world::World& World = TargetRuntime.GetWorld();
    core::Json Moved = core::Json::MakeArray();
    u32 LeftOut = 0;
    std::map<core::Uuid, EntityPlace> Now;
    World.Each<world::TransformComponent>([&](world::EntityId Entity, const world::TransformComponent& Transform) {
        if (World.TryGet<world::ChildOfComponent>(Entity) != nullptr) {
            return;
        }
        const core::Uuid Id = World.GetUuid(Entity);
        const auto Before = Places.find(Id);
        if (Before != Places.end() && glm::length(Transform.Position.OffsetFrom(Before->second.Position)) < MovedM &&
            std::abs(glm::dot(Transform.Rotation, Before->second.Rotation)) > SameRotationDot) {
            Now.emplace(Id, Before->second);
            return;
        }
        Now.emplace(Id, EntityPlace{.Position = Transform.Position, .Rotation = Transform.Rotation});
        if (Moved.Size() == MaxEntitiesInMoment) {
            ++LeftOut;
            return;
        }
        const auto* const Name = World.TryGet<world::NameComponent>(Entity);
        Moved.PushBack({
            {"uuid", Id.ToString()},
            {"name", Name != nullptr ? Name->Name : std::string()},
            {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Transform.Position)},
            {"rotation", core::FieldCodec<core::Quat>::ToJson(Transform.Rotation)},
        });
    });
    core::Json Gone = core::Json::MakeArray();
    for (const auto& [Id, Place] : Places) {
        if (!Now.contains(Id)) {
            Gone.PushBack(Id.ToString());
        }
    }
    Places = std::move(Now);
    Moment["entities"] = std::move(Moved);
    if (!Gone.IsEmpty()) {
        Moment["entities_gone"] = std::move(Gone);
    }
    if (LeftOut > 0u) {
        Moment["entities_left_out"] = LeftOut;
    }
}

// In game time, like time_sec of a moment; what ended before the recording began is left out.
core::Json RecordingMetadata::DescribeInput() const {
    const f64 StartSec = Moments[usize{0}]["time_sec"].AsF64().value_or(0.0);
    core::Json Input = core::Json::MakeArray();
    for (const runtime::InputActionSpan& Span : TargetRuntime.DescribeRecordedPlay().Inputs) {
        if (Span.EndSec >= StartSec) {
            Input.PushBack({
                {"action", std::string(Span.Action.GetText())},
                {"start_time_sec", Span.StartSec},
                {"end_time_sec", Span.EndSec},
            });
        }
    }
    return Input;
}

core::Json RecordingMetadata::Build() {
    core::Json Recording{
        {"frames_per_sec", FramesPerSec},
        {"frames", Frames},
        {"input", DescribeInput()},
        {"moments", std::move(Moments)},
        {"log", std::move(Log)},
        {"log_lines_left_out", LogLinesLeftOut},
    };
    if (core::Result<core::Json> Replay = TargetRuntime.BuildInputRecording(); Replay) {
        Recording["replay"] = *std::move(Replay);
    } else {
        Recording["no_replay"] = Replay.error().Message;
    }
    core::Json Metadata = std::move(LastFrame);
    Metadata["recording"] = std::move(Recording);
    return Metadata;
}

core::Result<core::Json> SelectRecordedMoment(core::Json Metadata, f64 AtSec) {
    const core::Json& Moments = Metadata["recording"]["moments"];
    if (!Moments.IsArray() || Moments.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, "at_sec is for recordings; this is a capture of one moment");
    }
    const auto Distance = [AtSec](const core::Json& Moment) {
        return std::abs(Moment["at_sec"].AsF64().value_or(0.0) - AtSec);
    };
    const std::span<const core::Json> All = Moments.Elements();
    const usize Chosen = static_cast<usize>(std::ranges::min_element(All, std::ranges::less{}, Distance) - All.begin());

    std::set<std::string> Movers;
    for (const core::Json& Moment : All.subspan(1u)) {
        for (const core::Json& Entity : Moment["entities"].Elements()) {
            Movers.insert(Entity.StringOr("uuid"));
        }
    }
    std::map<std::string, core::Json> Places;
    for (const core::Json& Moment : All.first(Chosen + 1u)) {
        for (const core::Json& Entity : Moment["entities"].Elements()) {
            if (const std::string Id = Entity.StringOr("uuid"); Movers.contains(Id)) {
                Places.insert_or_assign(Id, Entity);
            }
        }
        for (const core::Json& Gone : Moment["entities_gone"].Elements()) {
            if (const std::string* const Id = Gone.AsString(); Id != nullptr) {
                Places.erase(*Id);
            }
        }
    }
    core::Json State = All[Chosen];
    core::Json Entities = core::Json::MakeArray();
    for (auto& [Id, Entity] : Places) {
        Entities.PushBack(std::move(Entity));
    }
    State["entities"] = std::move(Entities);
    State.Erase("entities_gone");
    for (const auto& [Key, Value] : State.Members()) {
        Metadata[Key] = Value;
    }
    return Metadata;
}

void ShortenRecording(core::Json& Metadata) {
    core::Json* const Recording = Metadata.Find("recording");
    if (Recording == nullptr) {
        return;
    }
    (*Recording)["moments"] = (*Recording)["moments"].Size();
    if (core::Json* const Replay = Recording->Find("replay"); Replay != nullptr) {
        *Replay = {
            {"tick_count", (*Replay)["tick_count"]},
            {"unrepeated_changes", (*Replay)["unrepeated_changes"]},
        };
    }
}

core::Result<core::Json> ReadCaptureMetadata(
    const runtime::Runtime& Engine,
    const std::string& Path,
    std::optional<f64> AtSec
) {
    const core::Result<std::string> Physical = ResolveAgentReadPath(Engine, Path);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    const std::filesystem::path File = platform::Utf8ToPath(*Physical);
    const bool Video = core::ToLowerAscii(File.extension().string()) == ".mp4";
    const core::Result<std::string> Text = Video ? ReadMp4CaptureMetadata(File) : render::ReadPngCaptureMetadata(File);
    if (!Text) {
        return core::Fail(
            Text.error().Code,
            std::format(
                "'{}' has no '{}' capture metadata ({}); only images and videos the engine saved carry it",
                Path,
                render::CaptureMetadataPngKey,
                Text.error().Message
            )
        );
    }
    core::Result<core::Json> Metadata = core::Json::Parse(*Text);
    if (!Metadata) {
        return core::Fail(std::move(Metadata).error().WithContext(std::format("'{}' capture metadata", Path)));
    }
    if (!Metadata->IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' capture metadata is not a JSON object", Path)
        );
    }
    if (AtSec.has_value()) {
        return SelectRecordedMoment(*std::move(Metadata), *AtSec);
    }
    return Metadata;
}

}  // namespace plana::agent
