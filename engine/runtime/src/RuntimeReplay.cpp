// Input recording and replay (ARCHITECTURE 3.6, Input Replay): the runtime records the input every fixed tick
// resolved since the scene started, writes it as a .replay.json document on request, and replays such a document by
// feeding its ticks instead of live input.

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonRead.h"
#include "plana/core/Log.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"

namespace plana::runtime {

namespace {

constexpr u64 ReplaySchemaVersion = 1;
// One hour of play is kept; a longer session replays its first hour only (scene_reload starts a new recording).
constexpr f64 MaxRecordingSec = 3600.0;
// Ticks run per rendered frame while a replay catches up to the part to watch.
constexpr u32 ReplayCatchUpTicksPerFrame = 600;
// A long session of tuning sliders would otherwise grow the list without end.
constexpr usize MaxUnrepeatedChanges = 64;

[[nodiscard]] u64 HashBytes(u64 Hash, const void* Data, usize Size) noexcept {
    const auto* Bytes = static_cast<const u8*>(Data);
    for (usize Index = 0; Index < Size; ++Index) {
        Hash ^= Bytes[Index];
        Hash *= 0x100000001B3ULL;
    }
    return Hash;
}

[[nodiscard]] bool SameBits(f64 Lhs, f64 Rhs) noexcept {
    return std::bit_cast<u64>(Lhs) == std::bit_cast<u64>(Rhs);
}

// Warns for each prefab the recording names whose file can no longer be read or has other content now: the replay
// spawns what the file says today, so it may end differently. Recordings without "prefabs" are not checked.
void CheckRecordedPrefabs(world::World& Target, const nlohmann::json& Recording, nlohmann::json& OutWarnings) {
    const nlohmann::json* const Prefabs = core::JsonFind(Recording, "prefabs");
    if (Prefabs == nullptr || !Prefabs->is_object()) {
        return;
    }
    for (const auto& [Path, RecordedHash] : Prefabs->items()) {
        const std::string* const Recorded = core::JsonAsString(RecordedHash);
        std::string Error;
        const auto Template = Target.GetPrefabs().Get(Target, world::PrefabPath(Path), Error);
        if (Template == nullptr) {
            OutWarnings.push_back(std::format("prefab '{}' cannot be read now: {}", Path, Error));
            continue;
        }
        const std::string Current = std::format("{:016x}", Template->ContentHash);
        if (Recorded == nullptr || *Recorded != Current) {
            OutWarnings.push_back(
                std::format(
                    "prefab '{}' changed since the recording; the replay spawns the current file and may end "
                    "differently",
                    Path
                )
            );
        }
    }
}

}  // namespace

std::string Runtime::ComputeSimulationStateHash() const {
    const world::World& SimWorld = Self->ActiveWorld;
    const std::vector<std::string> PerFrameComponents = Self->Systems.GetStageWrites(world::SystemStage::RenderSync);
    u64 Hash = 0xCBF29CE484222325ULL;
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        if (SimWorld.Has<world::FreeFlyCameraComponent>(Entity)) {
            continue;  // The free-fly viewer moves per rendered frame (ApplyFreeCameraInput); nothing simulated reads
                       // it.
        }
        nlohmann::json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFlags::Inspectable);
        for (const std::string& Component : PerFrameComponents) {
            EntityJson["components"].erase(Component);
        }
        const std::string Text = EntityJson.dump();
        Hash = HashBytes(Hash, Text.data(), Text.size());
        const std::span<const core::Mat4> Pose = anim::FindModelSpaceMatrices(SimWorld, Entity);
        if (!Pose.empty()) {
            Hash = HashBytes(Hash, Pose.data(), Pose.size_bytes());
        }
    }
    if (!SimWorld.GetGameResources().empty()) {
        const std::string GameResourcesText = core::ToCompactJsonText(SimWorld.SerializeGameResources());
        Hash = HashBytes(Hash, GameResourcesText.data(), GameResourcesText.size());
    }
    return std::format("fnv1a64:{:016x}", Hash);
}

void Runtime::BeginInputRecording() {
    Impl::InputRecordingState& Recording = Self->Recording;
    Recording.StartPending = false;
    Recording.StartTick = Self->Stats.SimTicksExecuted;
    Recording.ScenePath = Self->WatchedSceneLogicalPath;
    Recording.StartScene = nlohmann::json::parse(Self->LastLoadedSceneText, nullptr, false);
    if (Recording.StartScene.is_discarded() || !Recording.StartScene.is_object()) {
        Recording.StartScene = nlohmann::json{
            {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
            {"scene_name", Self->ActiveWorld.GetSceneName()},
            {"entities", nlohmann::json::array()},
        };
        if (!Self->ActiveWorld.GetRequiredGameModule().empty()) {
            Recording.StartScene["required_game_module"] = Self->ActiveWorld.GetRequiredGameModule();
        }
    }
    std::vector<core::Uuid> Skipped;
    core::Json StartScene = Recording.StartScene;
    Self->SceneEdits.ApplyTo(StartScene, Skipped);
    Recording.StartScene = StartScene;
    Recording.Tuning = nlohmann::json::object();
    Recording.TuningRevisions.clear();
    for (const world::TuningDomainEntry& Entry : Self->TuningRegistry.GetEntries()) {
        if (Entry.SnapshotFunction) {
            Recording.Tuning[Entry.Name] = Entry.SnapshotFunction();
        }
        Recording.TuningRevisions.push_back(Entry.GetRevisionFunction ? Entry.GetRevisionFunction() : 0u);
    }
    Recording.WorldSeed = Self->ActiveWorld.GetDeterministicSeed();
    Recording.SceneEditRecordCount = Self->SceneEdits.GetRecordCount();
    Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
    Recording.UnrepeatedChanges = nlohmann::json::array();
    const u64 MaxTicks = static_cast<u64>(std::ceil(MaxRecordingSec / Self->Config.FixedTimestepSec));
    Recording.Ticks.Reset(MaxTicks);
}

void Runtime::RecordTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    Impl::InputRecordingState& Recording = Self->Recording;
    if (Recording.StartPending) {
        BeginInputRecording();
    }
    // Changes made between ticks that a replay does not repeat: world edits, Hot Reload, tuning.
    std::vector<std::string> Changes;
    const u64 EditCount = Self->SceneEdits.GetRecordCount();
    if (EditCount != Recording.SceneEditRecordCount) {
        Changes.emplace_back("scene_edit");
        Recording.SceneEditRecordCount = EditCount;
    }
    if (Self->Stats.HotReloadEventsApplied != Recording.HotReloadEvents) {
        Changes.emplace_back("hot_reload");
        Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
    }
    const std::vector<world::TuningDomainEntry>& Domains = Self->TuningRegistry.GetEntries();
    Recording.TuningRevisions.resize(Domains.size(), 0u);
    for (usize Index = 0; Index < Domains.size(); ++Index) {
        const u64 Revision = Domains[Index].GetRevisionFunction ? Domains[Index].GetRevisionFunction() : 0u;
        if (Revision != Recording.TuningRevisions[Index]) {
            Changes.push_back("tuning:" + Domains[Index].Name);
            Recording.TuningRevisions[Index] = Revision;
        }
    }
    for (std::string& Change : Changes) {
        if (Recording.UnrepeatedChanges.size() < MaxUnrepeatedChanges) {
            Recording.UnrepeatedChanges.push_back(
                nlohmann::json{{"tick", Self->Stats.SimTicksExecuted}, {"change", std::move(Change)}}
            );
        }
    }
    (void)Recording.Ticks.Append(Actions, SimDeltaSec);
}

bool Runtime::BuildInputRecording(nlohmann::json& OutRecording, std::string& OutError) {
    const Impl::InputRecordingState& Recording = Self->Recording;
    if (Recording.StartPending || Recording.Ticks.GetTickCount() == 0) {
        OutError = "nothing recorded yet: no tick has run since the scene started";
        return false;
    }
    const gameplay::IGameModule* Module = Self->Config.GameModule;
    OutRecording = nlohmann::json{
        {"schema_version", ReplaySchemaVersion},
        {"scene_path", Recording.ScenePath},
        {"start_scene", Recording.StartScene},
        {"tuning", Recording.Tuning},
        {"world_seed", Recording.WorldSeed},
        {"fixed_timestep_sec", Self->Config.FixedTimestepSec},
        {"start_tick", Recording.StartTick},
        {"tick_count", Recording.Ticks.GetTickCount()},
        {"game_module", Module != nullptr ? std::string(Module->GetName()) : std::string()},
        {"end_state_hash", ComputeSimulationStateHash()},
        {"unrepeated_changes", Recording.UnrepeatedChanges},
        {"ticks", Recording.Ticks.ToJson(Self->Config.FixedTimestepSec)},
    };
    // The prefab files the recording used, by content hash: a replay warns when one changed since.
    nlohmann::json Prefabs = nlohmann::json::object();
    for (const auto& [Path, Hash] : Self->ActiveWorld.GetPrefabs().ListContentHashes()) {
        Prefabs[Path] = std::format("{:016x}", Hash);
    }
    OutRecording["prefabs"] = std::move(Prefabs);
    if (Recording.Ticks.IsFull()) {
        OutRecording["truncated"] = true;
        // The end state is past the recorded ticks: nothing to compare against.
        OutRecording["end_state_hash"] = "";
    }
    return true;
}

bool Runtime::StartReplay(
    const nlohmann::json& Recording,
    f64 WatchLastSec,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    if (!Recording.is_object()) {
        OutError = "replay file: must be a JSON object";
        return false;
    }
    const auto Require = [&](const char* Key, auto HasType, const char* What) {
        if (!Recording.contains(Key) || !HasType(Recording[Key])) {
            OutError = std::format("replay file: '{}' must be {}", Key, What);
            return false;
        }
        return true;
    };
    const auto IsWholeNumber = [](const nlohmann::json& Value) {
        // nlohmann stores a parsed non-negative integer as unsigned, but one built in code may be signed.
        return Value.is_number_unsigned() || (Value.is_number_integer() && Value.get<i64>() >= 0);
    };
    const auto IsObject = [](const nlohmann::json& Value) {
        return Value.is_object();
    };
    const auto IsString = [](const nlohmann::json& Value) {
        return Value.is_string();
    };
    if (!Require("schema_version", IsWholeNumber, "a whole number") ||
        !Require("scene_path", IsString, "a string (empty when the scene had no file)") ||
        !Require("start_scene", IsObject, "a scene object") || !Require("tuning", IsObject, "an object") ||
        !Require("world_seed", IsWholeNumber, "a whole number") ||
        !Require(
            "fixed_timestep_sec",
            [](const nlohmann::json& Value) {
                return Value.is_number();
            },
            "a number"
        ) ||
        !Require("start_tick", IsWholeNumber, "a whole number") ||
        !Require(
            "ticks",
            [](const nlohmann::json& Value) {
                return Value.is_array();
            },
            "an array"
        )) {
        return false;
    }
    const std::string ScenePath = Recording["scene_path"].get<std::string>();
    const std::string RecordedModule = (Recording.contains("game_module") && Recording["game_module"].is_string())
        ? Recording["game_module"].get<std::string>()
        : std::string();
    const std::string ExpectedHash = (Recording.contains("end_state_hash") && Recording["end_state_hash"].is_string())
        ? Recording["end_state_hash"].get<std::string>()
        : std::string();
    if (Recording["schema_version"].get<u64>() != ReplaySchemaVersion) {
        OutError = std::format(
            "replay file: schema_version {} is not supported (this build reads {})",
            Recording["schema_version"].get<u64>(),
            ReplaySchemaVersion
        );
        return false;
    }
    const f64 RecordedTimestepSec = Recording["fixed_timestep_sec"].get<f64>();
    if (!SameBits(RecordedTimestepSec, Self->Config.FixedTimestepSec)) {
        OutError = std::format(
            "replay file: recorded with a {} s fixed tick, this engine runs {} s; start the engine with the same tick",
            RecordedTimestepSec,
            Self->Config.FixedTimestepSec
        );
        return false;
    }
    InputTickLog Ticks;
    if (!Ticks.FromJson(Recording["ticks"], RecordedTimestepSec, OutError)) {
        OutError = "replay file: " + OutError;
        return false;
    }
    if (Ticks.GetTickCount() == 0) {
        OutError = "replay file: no ticks";
        return false;
    }

    nlohmann::json Warnings = nlohmann::json::array();
    const gameplay::IGameModule* Module = Self->Config.GameModule;
    const std::string ModuleName = Module != nullptr ? std::string(Module->GetName()) : std::string();
    if (RecordedModule != ModuleName) {
        Warnings.push_back(
            std::format("recorded with game module '{}', this engine runs '{}'", RecordedModule, ModuleName)
        );
    }
    for (const auto& [Domain, Snapshot] : Recording["tuning"].items()) {
        const world::TuningDomainEntry* Entry = Self->TuningRegistry.Find(Domain);
        std::string Error;
        if (Entry == nullptr || !Entry->LoadFromJsonFunction) {
            Warnings.push_back(std::format("tuning '{}' does not exist here and was not restored", Domain));
        } else if (!Entry->LoadFromJsonFunction(Snapshot, Error)) {
            Warnings.push_back(std::format("tuning '{}' was not restored: {}", Domain, Error));
        }
    }
    CheckRecordedPrefabs(Self->ActiveWorld, Recording, Warnings);
    const nlohmann::json& StartScene = Recording["start_scene"];
    if (!LoadSceneJson(ScenePath, StartScene, core::ToCanonicalJsonText(StartScene), OutError)) {
        OutError = "replay file: start_scene: " + OutError;
        return false;
    }
    if (Recording.contains("unrepeated_changes") && Recording["unrepeated_changes"].is_array() &&
        !Recording["unrepeated_changes"].empty()) {
        Warnings.push_back(
            std::format(
                "{} change(s) were made while recording (see unrepeated_changes); the replay does not repeat them and "
                "may "
                "end differently",
                Recording["unrepeated_changes"].size()
            )
        );
    }

    Self->ActiveWorld.SetDeterministicSeed(Recording["world_seed"].get<u64>());
    Self->Stats.SimTicksExecuted = Recording["start_tick"].get<u64>();
    Self->SimulationPaused = false;
    Self->PendingSimulationSteps = 0;

    Impl::ReplayState& Replay = Self->Replay;
    Replay.Ticks = std::move(Ticks);
    Replay.Active = true;
    Replay.Phase = "playing";
    Replay.NextTick = 0;
    Replay.Source = ScenePath;
    Replay.ExpectedStateHash = ExpectedHash;
    Replay.Result = nlohmann::json::object();
    const u64 TickCount = Replay.Ticks.GetTickCount();
    const u64 WatchTicks =
        (WatchLastSec < 0.0) ? TickCount : static_cast<u64>(std::llround(WatchLastSec / Self->Config.FixedTimestepSec));
    Replay.FastUntilTick = (WatchTicks >= TickCount) ? 0u : TickCount - WatchTicks;

    OutResult = nlohmann::json{
        {"tick_count", TickCount},
        {"duration_sec", static_cast<f64>(TickCount) * Self->Config.FixedTimestepSec},
        {"start_tick", Self->Stats.SimTicksExecuted},
        {"watch_from_tick", Self->Stats.SimTicksExecuted + Replay.FastUntilTick},
        {"warnings", std::move(Warnings)},
    };
    PLANA_LOG_INFO(Runtime, "Replaying {} ticks of '{}'", TickCount, Replay.Source);
    return true;
}

void Runtime::StopReplay() noexcept {
    if (Self->Replay.Active) {
        Self->Replay.Active = false;
        Self->Replay.Phase = "stopped";
    }
}

bool Runtime::IsReplayActive() const noexcept {
    return Self->Replay.Active;
}

nlohmann::json Runtime::InspectReplay() const {
    const Impl::ReplayState& Replay = Self->Replay;
    const Impl::InputRecordingState& Recording = Self->Recording;
    const u64 RecordedTicks = Recording.StartPending ? 0u : Recording.Ticks.GetTickCount();
    return nlohmann::json{
        {"phase", Replay.Phase},
        {"tick", Replay.NextTick},
        {"tick_count", Replay.Ticks.GetTickCount()},
        {"result", Replay.Result},
        {"recording",
         {
             {"start_tick", Recording.StartPending ? Self->Stats.SimTicksExecuted : Recording.StartTick},
             {"tick_count", RecordedTicks},
             {"duration_sec", static_cast<f64>(RecordedTicks) * Self->Config.FixedTimestepSec},
             {"full", !Recording.StartPending && Recording.Ticks.IsFull()},
             {"unrepeated_changes", Recording.StartPending ? nlohmann::json::array() : Recording.UnrepeatedChanges},
         }},
    };
}

bool Runtime::IsReplayCatchingUp() const noexcept {
    return Self->Replay.NextTick < Self->Replay.FastUntilTick;
}

u32 Runtime::GetReplayTicksThisFrame(u32 SteppedTicks) const noexcept {
    const Impl::ReplayState& Replay = Self->Replay;
    const u64 Remaining = Replay.Ticks.GetTickCount() - std::min(Replay.NextTick, Replay.Ticks.GetTickCount());
    if (IsReplayCatchingUp()) {
        const u64 CatchUp = std::min<u64>(Replay.FastUntilTick - Replay.NextTick, ReplayCatchUpTicksPerFrame);
        return static_cast<u32>(CatchUp);
    }
    return static_cast<u32>(std::min<u64>(SteppedTicks, Remaining));
}

void Runtime::ReadReplayTick(platform::ResolvedInputActions& InOutActions, f64& OutSimDeltaSec) {
    Impl::ReplayState& Replay = Self->Replay;
    Replay.Ticks.ReadTick(Replay.NextTick, InOutActions, OutSimDeltaSec);
    ++Replay.NextTick;
}

void Runtime::FinishReplayIfDone() {
    Impl::ReplayState& Replay = Self->Replay;
    if (!Replay.Active || Replay.NextTick < Replay.Ticks.GetTickCount()) {
        return;
    }
    Replay.Active = false;
    Replay.Phase = "finished";
    const std::string ActualHash = ComputeSimulationStateHash();
    Replay.Result = nlohmann::json{
        {"end_tick", Self->Stats.SimTicksExecuted},
        {"expected_state_hash", Replay.ExpectedStateHash},
        {"actual_state_hash", ActualHash},
    };
    if (Replay.ExpectedStateHash.empty()) {
        Replay.Result["matches"] = nullptr;
    } else {
        Replay.Result["matches"] = (ActualHash == Replay.ExpectedStateHash);
    }
    // Hold the last recorded moment on screen so it can be inspected.
    Self->SimulationPaused = true;
    Self->PendingSimulationSteps = 0;
    PLANA_LOG_INFO(
        Runtime,
        "Replay finished at tick {}: state {}",
        Self->Stats.SimTicksExecuted,
        Replay.ExpectedStateHash.empty()               ? "not compared"
            : (ActualHash == Replay.ExpectedStateHash) ? "matches the recording"
                                                       : "differs from the recording"
    );
}

}  // namespace plana::runtime
