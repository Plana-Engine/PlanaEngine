#include "plana/runtime/SequenceFormat.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <set>
#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::runtime {

namespace {

[[nodiscard]] core::Result<void> Refuse(std::string Problem) {
    return core::Fail(core::ErrorCode::InvalidData, std::move(Problem));
}

[[nodiscard]] core::Result<void> CheckTrackContent(const SequenceTrack& Track) {
    const bool HasClip = Track.Clip.IsSet();
    const bool HasKeys = !Track.Keys.empty();
    if (Track.PreviewPrefab.IsSet() && Track.Type != SequenceTrackType::Animation) {
        return Refuse("only an Animation track has a preview_prefab");
    }
    if (Track.Type == SequenceTrackType::Audio) {
        return Track.Sound.IsSet() && !HasClip && !HasKeys ? core::Result<void>{}
                                                           : Refuse("an Audio track has a sound and no clip or keys");
    }
    if (Track.Sound.IsSet() || Track.SoundCategory.has_value()) {
        return Refuse("only an Audio track has a sound");
    }
    if (Track.Name.IsEmpty()) {
        return Refuse("name: names the entity it moves, as the player's Bindings link it");
    }
    if (Track.Type == SequenceTrackType::Camera && HasClip == HasKeys) {
        return Refuse("a Camera track has either clip or keys");
    }
    if (Track.Type != SequenceTrackType::Camera && (!HasClip || HasKeys)) {
        return Refuse(std::format("a {} track has a clip and no keys", core::EnumName(Track.Type)));
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckKeys(const SequenceTrack& Track) {
    for (usize Index = 0; Index < Track.Keys.size(); ++Index) {
        const SequenceKey& Key = Track.Keys[Index];
        if (Key.TimeSec < 0.0f) {
            return Refuse(std::format("keys[{}].time_sec: must be a time from 0", Index));
        }
        if (Index > 0 && Key.TimeSec < Track.Keys[Index - 1].TimeSec) {
            return Refuse(std::format("keys[{}].time_sec: keys go in time order", Index));
        }
        if (Index > 1 && Key.TimeSec == Track.Keys[Index - 2].TimeSec) {
            return Refuse(std::format("keys[{}].time_sec: at most two keys (a cut) share a time", Index));
        }
        if (Key.FovYDeg.has_value() && (Track.Type != SequenceTrackType::Camera || *Key.FovYDeg <= 0.0f)) {
            return Refuse(std::format("keys[{}].fov_y_deg: only a Camera key has one, above 0", Index));
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckTracks(const std::vector<SequenceTrack>& Tracks) {
    std::set<core::StringId> Names;
    bool HasCamera = false;
    for (usize Index = 0; Index < Tracks.size(); ++Index) {
        const SequenceTrack& Track = Tracks[Index];
        core::Result<void> Checked = CheckTrackContent(Track);
        if (Checked) {
            Checked = CheckKeys(Track);
        }
        if (!Checked) {
            return core::Fail(std::move(Checked).error().WithContext(std::format("tracks[{}]", Index)));
        }
        if (!Track.Name.IsEmpty() && !Names.insert(Track.Name).second) {
            return Refuse(std::format("tracks[{}].name: '{}' names another track too", Index, Track.Name.GetText()));
        }
        if (Track.Type == SequenceTrackType::Camera && std::exchange(HasCamera, true)) {
            return Refuse(
                std::format("tracks[{}]: one Camera track per sequence (cut with two keys at one time)", Index)
            );
        }
    }
    return {};
}

void ReadKey(core::JsonObjectReader& Reader, SequenceKey& Out) {
    core::Vec3 PitchYawRollDeg{0.0f};
    Reader.ReadRequired("time_sec", Out.TimeSec);
    Reader.ReadRequired("position", Out.Position);
    Reader.Read("rotation", PitchYawRollDeg);
    Reader.Read("fov_y_deg", Out.FovYDeg);
    Out.Rotation = core::QuatFromPitchYawRollDeg(PitchYawRollDeg);
}

void ReadTrack(core::JsonObjectReader& Reader, SequenceTrack& Out) {
    Reader.Read("name", Out.Name);
    Reader.ReadRequired("type", Out.Type);
    Reader.Read("clip", Out.Clip);
    Reader.Read("sound", Out.Sound);
    Reader.Read("sound_category", Out.SoundCategory);
    Reader.Read("offset_sec", Out.OffsetSec);
    Reader.Read("preview_prefab", Out.PreviewPrefab);
    Reader.ReadArray("keys", Out.Keys, ReadKey);
}

}  // namespace

core::Result<SequenceDescription> SequenceFormat::Parse(const core::Json& Root, std::string_view Path) {
    core::JsonObjectReader Reader(Root, std::string(Path));
    i32 SchemaVersion = 0;
    SequenceDescription Out{};
    Reader.ReadRequired("schema_version", SchemaVersion);
    if (SchemaVersion != SequenceSchemaVersion) {
        Reader.Fail("schema_version", std::format("expected {}", SequenceSchemaVersion));
    }
    Reader.Read("lock_player_input", Out.LockPlayerInput);
    Reader.Read("hold_at_end", Out.HoldAtEnd);
    Reader.ReadRequiredArray("tracks", Out.Tracks, ReadTrack);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Checked = CheckTracks(Out.Tracks); !Checked) {
        std::string Message = std::format("{}.{}", Path, Checked.error().Message);
        return core::Fail(Checked.error().Code, std::move(Message));
    }
    return Out;
}

void SequenceFormat::Inspect(const Document& Sequence, core::Json& Out) {
    core::Json Tracks = core::Json::MakeArray();
    for (const SequenceTrack& Track : Sequence.Tracks) {
        Tracks.PushBack({{"name", std::string(Track.Name.GetText())}, {"type", core::EnumName(Track.Type)}});
    }
    Out["tracks"] = std::move(Tracks);
    Out["lock_player_input"] = Sequence.LockPlayerInput;
    Out["hold_at_end"] = Sequence.HoldAtEnd;
}

SampledKey SampleSequenceKeys(const std::vector<SequenceKey>& Keys, f32 TimeSec) {
    if (Keys.empty()) {
        return {};
    }
    const auto After = std::ranges::upper_bound(Keys, TimeSec, {}, &SequenceKey::TimeSec);
    if (After == Keys.begin()) {
        return {.Position = Keys.front().Position, .Rotation = Keys.front().Rotation, .FovYDeg = Keys.front().FovYDeg};
    }
    const SequenceKey& From = *std::prev(After);
    if (After == Keys.end()) {
        return {.Position = From.Position, .Rotation = From.Rotation, .FovYDeg = From.FovYDeg};
    }
    const SequenceKey& To = *After;
    const f32 Alpha = (TimeSec - From.TimeSec) / (To.TimeSec - From.TimeSec);
    std::optional<f32> Fov = From.FovYDeg;
    if (From.FovYDeg.has_value() && To.FovYDeg.has_value()) {
        Fov = glm::mix(*From.FovYDeg, *To.FovYDeg, Alpha);
    }
    return {
        .Position = glm::mix(From.Position, To.Position, Alpha),
        .Rotation = glm::normalize(glm::slerp(From.Rotation, To.Rotation, Alpha)),
        .FovYDeg = Fov,
    };
}

u32 CountSequenceKeyCutsCrossed(const std::vector<SequenceKey>& Keys, f32 FromSec, f32 ToSec) {
    u32 Cuts = 0;
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        const f32 Time = Keys[Index].TimeSec;
        if (Time == Keys[Index - 1].TimeSec && Time > FromSec && Time <= ToSec) {
            ++Cuts;
        }
    }
    return Cuts;
}

}  // namespace plana::runtime
