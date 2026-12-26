#include "PlayRecording.h"

#include <format>
#include <string_view>
#include <utility>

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
            return {{"Tick", Change.RecordingTick}, {"Request", Change.Name}, {"Fields", Change.Value}};
        case RepeatedChange::Kind::TuningPatch:
            return {{"Tick", Change.RecordingTick}, {"Domain", Change.Name}, {"Patch", Change.Value}};
        case RepeatedChange::Kind::TuningReplace:
            return {{"Tick", Change.RecordingTick}, {"Domain", Change.Name}, {"Replace", Change.Value}};
    }
    std::unreachable();
}

void ReadRepeatedChange(core::JsonObjectReader& Reader, RepeatedChange& Out) {
    Reader.ReadRequired("Tick", Out.RecordingTick);
    if (Reader.Has("Request")) {
        Out.What = RepeatedChange::Kind::Request;
        Reader.Read("Request", Out.Name);
        Reader.ReadRequired("Fields", Out.Value);
        return;
    }
    Reader.ReadRequired("Domain", Out.Name);
    const bool Replaces = Reader.Has("Replace");
    Out.What = Replaces ? RepeatedChange::Kind::TuningReplace : RepeatedChange::Kind::TuningPatch;
    Reader.ReadRequired(Replaces ? "Replace" : "Patch", Out.Value);
}

}  // namespace

core::Json UnrepeatedChangesToJson(const std::vector<UnrepeatedChange>& Changes) {
    core::Json List = core::Json::MakeArray();
    for (const UnrepeatedChange& Change : Changes) {
        List.PushBack({{"Tick", Change.SimTick}, {"Change", Change.What}});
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
        {"SchemaVersion", ReplaySchemaVersion},
        {"ScenePath", Start.ScenePath},
        {"StartScene", Start.Scene},
        {"StartInstanceEdits", Start.InstanceEdits.ToJson()},
        {"StartSave", Start.Save},
        {"StartUiScreens", std::move(UiScreens)},
        {"Tuning", Start.Tuning},
        {"WorldSeed", Start.WorldSeed},
        {"StartGameState", Start.GameState.GetText()},
        {"StartGamePause", Start.GamePause.GetText()},
        {"StartSaveSlots",
         core::FieldCodec<std::vector<gameplay::SaveSlotItem>>::ToJson(Start.SaveSlots, core::FieldFilter::All)},
        {"StartKeptResources", Start.KeptResources},
        {"FixedTimestepSec", FixedTimestepSec},
        {"StartTick", Start.SimTick},
        {"StartLocalPlayers", Start.LocalPlayers},
        {"TickCount", Ticks.GetTickCount()},
        {"GameModule", GameModule},
        {"EndStateHash", EndStateHash},
        {"UnrepeatedChanges", UnrepeatedChangesToJson(UnrepeatedChanges)},
        {"RepeatedChanges", std::move(Repeated)},
        {"Ticks", Ticks.ToJson(FixedTimestepSec)},
        {"OtherPlayerTicks", OtherPlayerTicks.ToJson(FixedTimestepSec)},
        {"Prefabs", PrefabHashes},
    };
    if (Ticks.IsFull()) {
        Root["Truncated"] = true;
    }
    return Root;
}

core::Result<PlayRecording> PlayRecording::FromJson(const core::Json& Root) {
    if (!Root.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: must be a JSON object");
    }
    core::JsonObjectReader Reader(Root, "replay file", core::JsonObjectReader::UnknownKeys::Allow);
    u64 SchemaVersion = 0;
    Reader.ReadRequired("SchemaVersion", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != ReplaySchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "replay file: SchemaVersion {} is not supported (this build reads {})",
                SchemaVersion,
                ReplaySchemaVersion
            )
        );
    }
    PlayRecording Recording;
    RecordedStart& Start = Recording.Start;
    Reader.ReadRequired("ScenePath", Start.ScenePath);
    ReadRequiredJsonObject(Reader, "StartScene", Start.Scene);
    core::Json InstanceEdits;
    ReadRequiredJsonObject(Reader, "StartInstanceEdits", InstanceEdits);
    Reader.Read("StartSave", Start.Save);
    Reader.Read("StartUiScreens", Start.UiScreens);
    ReadRequiredJsonObject(Reader, "Tuning", Start.Tuning);
    Reader.ReadRequired("WorldSeed", Start.WorldSeed);
    Reader.Read("StartGameState", Start.GameState);
    Reader.Read("StartGamePause", Start.GamePause);
    core::Json SaveSlots = core::Json::MakeArray();
    Reader.Read("StartSaveSlots", SaveSlots);
    Reader.Read("StartKeptResources", Start.KeptResources);
    Reader.ReadRequired("StartTick", Start.SimTick);
    Reader.Read("StartLocalPlayers", Start.LocalPlayers);
    if (!Reader.HasError() && (Start.LocalPlayers < 1u || Start.LocalPlayers > gameplay::MaxPlayerSlots)) {
        Reader.Fail("StartLocalPlayers", std::format("must be 1 to {}", gameplay::MaxPlayerSlots));
    }
    Reader.ReadRequired("FixedTimestepSec", Recording.FixedTimestepSec);
    Reader.Read("GameModule", Recording.GameModule);
    Reader.Read("EndStateHash", Recording.EndStateHash);
    Reader.ReadArray("RepeatedChanges", Recording.RepeatedChanges, ReadRepeatedChange);
    Reader.ReadArray(
        "UnrepeatedChanges",
        Recording.UnrepeatedChanges,
        [](core::JsonObjectReader& Item, UnrepeatedChange& Out) {
            Item.ReadRequired("Tick", Out.SimTick);
            Item.ReadRequired("Change", Out.What);
        }
    );
    Reader.Read("Prefabs", Recording.PrefabHashes);
    core::Json Ticks;
    Reader.ReadRequired("Ticks", Ticks);
    core::Json OtherPlayerTicks;
    Reader.Read("OtherPlayerTicks", OtherPlayerTicks);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::Result<world::SceneEditSet> ReadEdits = world::SceneEditSet::FromJson(InstanceEdits);
    if (!ReadEdits) {
        return core::Fail(std::move(ReadEdits).error().WithContext("replay file: StartInstanceEdits"));
    }
    Start.InstanceEdits = *std::move(ReadEdits);
    if (core::Result<void> Read = Recording.Ticks.FromJson(Ticks, Recording.FixedTimestepSec); !Read) {
        return core::Fail(std::move(Read).error().WithContext("replay file"));
    }
    core::Result<std::vector<gameplay::SaveSlotItem>> Slots =
        core::FieldCodec<std::vector<gameplay::SaveSlotItem>>::FromJson(SaveSlots);
    if (!Slots) {
        return core::Fail(std::move(Slots).error().WithContext("replay file: StartSaveSlots"));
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
