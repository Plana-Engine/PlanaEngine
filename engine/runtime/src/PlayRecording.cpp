#include "PlayRecording.h"

#include <format>
#include <string_view>
#include <utility>

#include "PlayerJoin.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Reflection.h"

namespace plana::runtime {

namespace {

constexpr u64 ReplaySchemaVersion = 4;

void ReadRequiredJsonObject(core::JsonObjectReader& Reader, std::string_view Key, core::Json& OutValue) {
    Reader.ReadRequired(Key, OutValue);
    if (!Reader.HasError() && !OutValue.IsObject()) {
        Reader.Fail(Key, "must be an object");
    }
}

[[nodiscard]] core::Json RepeatedChangeToJson(const RepeatedChange& Change) {
    switch (Change.What) {
        case RepeatedChange::Kind::Request:
            return {{"tick", Change.RecordingTick}, {"request", Change.Name}, {"fields", Change.Value}};
        case RepeatedChange::Kind::TuningPatch:
            return {{"tick", Change.RecordingTick}, {"domain", Change.Name}, {"patch", Change.Value}};
        case RepeatedChange::Kind::TuningReplace:
            return {{"tick", Change.RecordingTick}, {"domain", Change.Name}, {"replace", Change.Value}};
    }
    std::unreachable();
}

void ReadRepeatedChange(core::JsonObjectReader& Reader, RepeatedChange& Out) {
    Reader.ReadRequired("tick", Out.RecordingTick);
    if (Reader.Has("request")) {
        Out.What = RepeatedChange::Kind::Request;
        Reader.Read("request", Out.Name);
        Reader.ReadRequired("fields", Out.Value);
        return;
    }
    Reader.ReadRequired("domain", Out.Name);
    const bool Replaces = Reader.Has("replace");
    Out.What = Replaces ? RepeatedChange::Kind::TuningReplace : RepeatedChange::Kind::TuningPatch;
    Reader.ReadRequired(Replaces ? "replace" : "patch", Out.Value);
}

}  // namespace

core::Json UnrepeatedChangesToJson(const std::vector<UnrepeatedChange>& Changes) {
    core::Json List = core::Json::MakeArray();
    for (const UnrepeatedChange& Change : Changes) {
        List.PushBack({{"tick", Change.SimTick}, {"change", Change.What}});
    }
    return List;
}

core::Json PlayRecording::ToJson() const {
    core::Json UiScreens = core::Json::MakeArray();
    for (const std::string& Path : Start.UiScreens) {
        UiScreens.PushBack(Path);
    }
    core::Json Repeated = core::Json::MakeArray();
    for (const RepeatedChange& Change : RepeatedChanges) {
        Repeated.PushBack(RepeatedChangeToJson(Change));
    }
    core::Json Root{
        {"schema_version", ReplaySchemaVersion},
        {"scene_path", Start.ScenePath},
        {"start_scene", Start.Scene},
        {"start_instance_edits", Start.InstanceEdits.ToJson()},
        {"start_save", Start.Save},
        {"start_ui_screens", std::move(UiScreens)},
        {"tuning", Start.Tuning},
        {"world_seed", Start.WorldSeed},
        {"start_game_state", Start.GameState.GetText()},
        {"start_game_pause", Start.GamePause.GetText()},
        {"start_save_slots",
         core::FieldCodec<std::vector<gameplay::SaveSlotItem>>::ToJson(Start.SaveSlots, core::FieldFilter::All)},
        {"start_kept_resources", Start.KeptResources},
        {"fixed_timestep_sec", FixedTimestepSec},
        {"start_tick", Start.SimTick},
        {"start_local_players", Start.LocalPlayers},
        {"start_person", Start.Person.ToString()},
        {"tick_count", Ticks.GetTickCount()},
        {"game_module", GameModule},
        {"end_state_hash", EndStateHash},
        {"unrepeated_changes", UnrepeatedChangesToJson(UnrepeatedChanges)},
        {"repeated_changes", std::move(Repeated)},
        {"ticks", Ticks.ToJson(FixedTimestepSec)},
        {"other_player_ticks", OtherPlayerTicks.ToJson(FixedTimestepSec)},
        {"prefabs", PrefabHashes},
    };
    if (Ticks.IsFull()) {
        Root["truncated"] = true;
    }
    return Root;
}

core::Result<PlayRecording> PlayRecording::FromJson(const core::Json& Root) {
    if (!Root.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: must be a JSON object");
    }
    core::JsonObjectReader Reader(Root, "replay file", core::JsonObjectReader::UnknownKeys::Allow);
    u64 SchemaVersion = 0;
    Reader.ReadRequired("schema_version", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != ReplaySchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "replay file: schema_version {} is not supported (this build reads {})",
                SchemaVersion,
                ReplaySchemaVersion
            )
        );
    }
    PlayRecording Recording;
    RecordedStart& Start = Recording.Start;
    Reader.ReadRequired("scene_path", Start.ScenePath);
    ReadRequiredJsonObject(Reader, "start_scene", Start.Scene);
    core::Json InstanceEdits;
    ReadRequiredJsonObject(Reader, "start_instance_edits", InstanceEdits);
    Reader.Read("start_save", Start.Save);
    Reader.Read("start_ui_screens", Start.UiScreens);
    ReadRequiredJsonObject(Reader, "tuning", Start.Tuning);
    Reader.ReadRequired("world_seed", Start.WorldSeed);
    Reader.Read("start_game_state", Start.GameState);
    Reader.Read("start_game_pause", Start.GamePause);
    core::Json SaveSlots = core::Json::MakeArray();
    Reader.Read("start_save_slots", SaveSlots);
    Reader.Read("start_kept_resources", Start.KeptResources);
    Reader.ReadRequired("start_tick", Start.SimTick);
    Reader.Read("start_local_players", Start.LocalPlayers);
    if (!Reader.HasError() && (Start.LocalPlayers < 1u || Start.LocalPlayers > gameplay::MaxPlayerSlots)) {
        Reader.Fail("start_local_players", std::format("must be 1 to {}", gameplay::MaxPlayerSlots));
    }
    std::string PersonText = DefaultPerson.ToString();
    Reader.Read("start_person", PersonText);
    Start.Person = core::PersonId::Parse(PersonText).value_or(core::PersonId{});
    if (!Reader.HasError() && !Start.Person.IsValid()) {
        Reader.Fail("start_person", std::format("'{}' is not a Uuid", PersonText));
    }
    Reader.ReadRequired("fixed_timestep_sec", Recording.FixedTimestepSec);
    Reader.Read("game_module", Recording.GameModule);
    Reader.Read("end_state_hash", Recording.EndStateHash);
    Reader.ReadArray("repeated_changes", Recording.RepeatedChanges, ReadRepeatedChange);
    Reader.ReadArray(
        "unrepeated_changes",
        Recording.UnrepeatedChanges,
        [](core::JsonObjectReader& Item, UnrepeatedChange& Out) {
            Item.ReadRequired("tick", Out.SimTick);
            Item.ReadRequired("change", Out.What);
        }
    );
    Reader.Read("prefabs", Recording.PrefabHashes);
    core::Json Ticks;
    Reader.ReadRequired("ticks", Ticks);
    core::Json OtherPlayerTicks;
    Reader.Read("other_player_ticks", OtherPlayerTicks);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::Result<world::SceneEditSet> ReadEdits = world::SceneEditSet::FromJson(InstanceEdits);
    if (!ReadEdits) {
        return core::Fail(std::move(ReadEdits).error().WithContext("replay file: start_instance_edits"));
    }
    Start.InstanceEdits = *std::move(ReadEdits);
    if (core::Result<void> Read = Recording.Ticks.FromJson(Ticks, Recording.FixedTimestepSec); !Read) {
        return core::Fail(std::move(Read).error().WithContext("replay file"));
    }
    core::Result<std::vector<gameplay::SaveSlotItem>> Slots =
        core::FieldCodec<std::vector<gameplay::SaveSlotItem>>::FromJson(SaveSlots);
    if (!Slots) {
        return core::Fail(std::move(Slots).error().WithContext("replay file: start_save_slots"));
    }
    Start.SaveSlots = *std::move(Slots);
    if (!OtherPlayerTicks.IsNull()) {
        if (core::Result<void> Read = Recording.OtherPlayerTicks.FromJson(OtherPlayerTicks, Recording.FixedTimestepSec);
            !Read) {
            return core::Fail(std::move(Read).error().WithContext("replay file"));
        }
    }
    if (Recording.Ticks.GetTickCount() == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: no ticks");
    }
    return Recording;
}

}  // namespace plana::runtime
