// Input recording and replay (ARCHITECTURE 3.6, Input Replay): the runtime records the input every fixed tick
// resolved since the scene started, writes it as a .replay.json document on request, and replays such a document by
// feeding its ticks instead of live input.

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"

namespace plana::runtime {

namespace {

constexpr u64 ReplaySchemaVersion = 2;  // 2: start_instance_edits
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
void CheckRecordedPrefabs(world::World& Target, const core::Json& Recording, core::Json& OutWarnings) {
    const core::Json* const Prefabs = Recording.Find("prefabs");
    if (Prefabs == nullptr || !Prefabs->IsObject()) {
        return;
    }
    for (const auto& [Path, RecordedHash] : Prefabs->Members()) {
        const std::string* const Recorded = RecordedHash.AsString();
        const auto Template = Target.GetPrefabs().Get(Target, core::PrefabPath(Path));
        if (!Template) {
            OutWarnings.PushBack(std::format("prefab '{}' cannot be read now: {}", Path, Template.error().Message));
            continue;
        }
        const std::string Current = std::format("{:016x}", (*Template)->ContentHash);
        if (Recorded == nullptr || *Recorded != Current) {
            OutWarnings.PushBack(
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
    // Components the per-frame stages write follow the rendered frames, not the simulation.
    std::vector<std::string> PerFrameComponents = Self->Systems.GetStageWrites(world::SystemStage::FrameUpdate);
    for (std::string& Component : Self->Systems.GetStageWrites(world::SystemStage::Extract)) {
        PerFrameComponents.push_back(std::move(Component));
    }
    u64 Hash = 0xCBF29CE484222325ULL;
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        if (SimWorld.Has<world::FreeFlyCameraComponent>(Entity)) {
            continue;  // The free-fly viewer moves per rendered frame (ApplyFreeCameraInput); nothing simulated reads
                       // it.
        }
        core::Json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFlags::Inspectable);
        for (const std::string& Component : PerFrameComponents) {
            (void)EntityJson["components"].Erase(Component);
        }
        const std::string Text = core::ToCompactJsonText(EntityJson);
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
    Recording.StartScene = core::Json::Parse(Self->LastLoadedSceneText).value_or(core::Json());
    if (!Recording.StartScene.IsObject()) {
        Recording.StartScene = core::Json{
            {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
            {"scene_name", Self->ActiveWorld.GetSceneName()},
            {"entities", core::Json::MakeArray()},
        };
        if (!Self->ActiveWorld.GetRequiredGameModule().empty()) {
            Recording.StartScene["required_game_module"] = Self->ActiveWorld.GetRequiredGameModule();
        }
    }
    std::vector<core::Uuid> Skipped;
    world::SceneEditSet Edits = Self->SceneEdits;
    Recording.StartInstanceEdits = world::TakeInstanceEdits(Self->ActiveWorld, Edits);
    core::Json StartScene = Recording.StartScene;
    Edits.ApplyTo(StartScene, Skipped);
    Recording.StartScene = StartScene;
    Recording.Tuning = core::Json::MakeObject();
    for (const world::TuningDomainEntry& Entry : Self->TuningRegistry.GetEntries()) {
        if (Entry.SnapshotFunction) {
            Recording.Tuning[Entry.Name] = Entry.SnapshotFunction();
        }
    }
    Recording.TuningChanges = core::Json::MakeArray();
    const auto* const GameState = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>();
    Recording.StartGameState = GameState != nullptr ? GameState->Current : core::StringId{};
    Recording.WorldSeed = Self->ActiveWorld.GetDeterministicSeed();
    Recording.SceneEditRecordCount = Self->SceneEdits.GetRecordCount();
    Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
    Recording.UnrepeatedChanges = core::Json::MakeArray();
    const u64 MaxTicks = static_cast<u64>(std::ceil(MaxRecordingSec / Self->Config.GetFixedTimestepSec()));
    Recording.Ticks.Reset(MaxTicks);
}

void Runtime::RecordTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    Impl::InputRecordingState& Recording = Self->Recording;
    if (Recording.StartPending) {
        // Paused ticks run no game logic (the joining player gets its character on the first tick that moves), so the
        // recording starts with that tick: a replay loads the scene and does the same.
        if (SimDeltaSec == 0.0) {
            return;
        }
        // Physics starts here as it does in that replay. Bodies that paused ticks made for queries and debug drawing
        // would put the player's capsule after them, and Jolt solves contacts in body order.
        Self->Physics.ResetSimulationState();
        BeginInputRecording();
    }
    // Changes made between ticks that a replay does not repeat: world edits and Hot Reload (tuning changes are kept in
    // TuningChanges and made again).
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
    for (std::string& Change : Changes) {
        if (Recording.UnrepeatedChanges.Size() < MaxUnrepeatedChanges) {
            Recording.UnrepeatedChanges.PushBack(
                core::Json{{"tick", Self->Stats.SimTicksExecuted}, {"change", std::move(Change)}}
            );
        }
    }
    (void)Recording.Ticks.Append(Actions, SimDeltaSec);
}

void Runtime::RecordTuningChange(core::Json Change) {
    Impl::InputRecordingState& Recording = Self->Recording;
    if (Recording.StartPending) {
        return;
    }
    Change["tick"] = Recording.Ticks.GetTickCount();
    Recording.TuningChanges.PushBack(std::move(Change));
}

core::Result<core::Json> Runtime::BuildInputRecording() {
    const Impl::InputRecordingState& Recording = Self->Recording;
    if (Recording.StartPending || Recording.Ticks.GetTickCount() == 0) {
        return core::Fail(core::ErrorCode::Refused, "nothing recorded yet: no tick has run since the scene started");
    }
    const gameplay::IGameModule* Module = Self->Config.GameModule;
    core::Json Recorded{
        {"schema_version", ReplaySchemaVersion},
        {"scene_path", Recording.ScenePath},
        {"start_scene", Recording.StartScene},
        {"start_instance_edits", Recording.StartInstanceEdits},
        {"tuning", Recording.Tuning},
        {"world_seed", Recording.WorldSeed},
        {"start_game_state", Recording.StartGameState.GetText()},
        {"fixed_timestep_sec", Self->Config.GetFixedTimestepSec()},
        {"start_tick", Recording.StartTick},
        {"tick_count", Recording.Ticks.GetTickCount()},
        {"game_module", Module != nullptr ? std::string(Module->GetName()) : std::string()},
        {"end_state_hash", ComputeSimulationStateHash()},
        {"unrepeated_changes", Recording.UnrepeatedChanges},
        {"tuning_changes", Recording.TuningChanges},
        {"ticks", Recording.Ticks.ToJson(Self->Config.GetFixedTimestepSec())},
    };
    // The prefab files the recording used, by content hash: a replay warns when one changed since.
    core::Json Prefabs = core::Json::MakeObject();
    for (const auto& [Path, Hash] : Self->ActiveWorld.GetPrefabs().ListContentHashes()) {
        Prefabs[Path] = std::format("{:016x}", Hash);
    }
    Recorded["prefabs"] = std::move(Prefabs);
    if (Recording.Ticks.IsFull()) {
        Recorded["truncated"] = true;
        // The end state is past the recorded ticks: nothing to compare against.
        Recorded["end_state_hash"] = "";
    }
    return Recorded;
}

core::Result<core::Json> Runtime::StartReplay(const core::Json& Recording, f64 WatchLastSec) {
    if (!Recording.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: must be a JSON object");
    }
    std::string Problem;
    const auto Require = [&](const char* Key, auto HasType, const char* What) {
        if (!Recording.Contains(Key) || !HasType(Recording[Key])) {
            Problem = std::format("replay file: '{}' must be {}", Key, What);
            return false;
        }
        return true;
    };
    const auto IsWholeNumber = [](const core::Json& Value) {
        return Value.AsU64().has_value();
    };
    const auto IsObject = [](const core::Json& Value) {
        return Value.IsObject();
    };
    const auto IsString = [](const core::Json& Value) {
        return Value.IsString();
    };
    if (!Require("schema_version", IsWholeNumber, "a whole number") ||
        !Require("scene_path", IsString, "a string (empty when the scene had no file)") ||
        !Require("start_scene", IsObject, "a scene object") ||
        !Require("start_instance_edits", IsObject, "an object (uuid -> edits)") ||
        !Require("tuning", IsObject, "an object") || !Require("world_seed", IsWholeNumber, "a whole number") ||
        !Require(
            "fixed_timestep_sec",
            [](const core::Json& Value) {
                return Value.IsNumber();
            },
            "a number"
        ) ||
        !Require("start_tick", IsWholeNumber, "a whole number") ||
        !Require(
            "ticks",
            [](const core::Json& Value) {
                return Value.IsArray();
            },
            "an array"
        )) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Problem));
    }
    const std::string ScenePath = *Recording["scene_path"].AsString();
    const std::string RecordedModule = (Recording.Contains("game_module") && Recording["game_module"].IsString())
        ? *Recording["game_module"].AsString()
        : std::string();
    const std::string ExpectedHash = (Recording.Contains("end_state_hash") && Recording["end_state_hash"].IsString())
        ? *Recording["end_state_hash"].AsString()
        : std::string();
    if (Recording["schema_version"].AsU64().value_or(0) != ReplaySchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "replay file: schema_version {} is not supported (this build reads {})",
                Recording["schema_version"].AsU64().value_or(0),
                ReplaySchemaVersion
            )
        );
    }
    const f64 RecordedTimestepSec = Recording["fixed_timestep_sec"].AsF64().value_or(0.0);
    if (!SameBits(RecordedTimestepSec, Self->Config.GetFixedTimestepSec())) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "replay file: recorded at {:.4g} ticks a second, this game runs {} (fixed_tick_hz); replay it in a "
                "game with the same tick rate (--tick-rate in development builds)",
                RecordedTimestepSec > 0.0 ? 1.0 / RecordedTimestepSec : 0.0,
                Self->Config.Project.FixedTickHz
            )
        );
    }
    InputTickLog Ticks;
    if (core::Result<void> Read = Ticks.FromJson(Recording["ticks"], RecordedTimestepSec); !Read) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: " + Read.error().Message);
    }
    if (Ticks.GetTickCount() == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: no ticks");
    }

    core::Json Warnings = core::Json::MakeArray();
    const gameplay::IGameModule* Module = Self->Config.GameModule;
    const std::string ModuleName = Module != nullptr ? std::string(Module->GetName()) : std::string();
    if (RecordedModule != ModuleName) {
        Warnings.PushBack(
            std::format("recorded with game module '{}', this engine runs '{}'", RecordedModule, ModuleName)
        );
    }
    for (const auto& [Domain, Snapshot] : Recording["tuning"].Members()) {
        if (const core::Result<void> Restored = ReplaceTuning(Domain, Snapshot); !Restored) {
            Warnings.PushBack(std::format("tuning '{}' was not restored: {}", Domain, Restored.error().Message));
        }
    }
    const core::Json* const TuningChanges = Recording.Find("tuning_changes");
    if (TuningChanges != nullptr && !TuningChanges->IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: 'tuning_changes' must be an array");
    }
    CheckRecordedPrefabs(Self->ActiveWorld, Recording, Warnings);
    const core::Json& StartScene = Recording["start_scene"];
    if (const core::Result<void> Loaded = LoadSceneJson(ScenePath, StartScene, core::ToCanonicalJsonText(StartScene));
        !Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: start_scene: " + Loaded.error().Message);
    }
    if (const core::Result<void> Edited =
            world::ApplyInstanceEdits(Self->ActiveWorld, Recording["start_instance_edits"]);
        !Edited) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: start_instance_edits: " + Edited.error().Message);
    }
    if (Recording.Contains("unrepeated_changes") && Recording["unrepeated_changes"].IsArray() &&
        !Recording["unrepeated_changes"].IsEmpty()) {
        Warnings.PushBack(
            std::format(
                "{} change(s) were made while recording (see unrepeated_changes); the replay does not repeat them and "
                "may "
                "end differently",
                Recording["unrepeated_changes"].Size()
            )
        );
    }

    if (const auto* const GameState = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>();
        GameState != nullptr) {
        // A replay started from a pause menu or another state than the recording would play on in that state.
        gameplay::GameStateResource Started = *GameState;
        Started.Current = core::StringId::FromText(Recording.StringOr("start_game_state"));
        Started.Exited = {};
        Started.Entered = {};
        Self->ActiveWorld.SetResource(std::move(Started));
    }
    Self->ActiveWorld.SetDeterministicSeed(Recording["world_seed"].AsU64().value_or(0));
    Self->Stats.SimTicksExecuted = Recording["start_tick"].AsU64().value_or(0);
    Self->SimulationPaused = false;
    Self->PendingSimulationSteps = 0;

    Impl::ReplayState& Replay = Self->Replay;
    Replay.Ticks = std::move(Ticks);
    Replay.TuningChanges = TuningChanges != nullptr ? *TuningChanges : core::Json::MakeArray();
    Replay.NextTuningChange = 0;
    Replay.Active = true;
    Replay.Phase = "playing";
    Replay.NextTick = 0;
    Replay.Source = ScenePath;
    Replay.ExpectedStateHash = ExpectedHash;
    Replay.Result = core::Json::MakeObject();
    const u64 TickCount = Replay.Ticks.GetTickCount();
    const u64 WatchTicks = (WatchLastSec < 0.0)
        ? TickCount
        : static_cast<u64>(std::llround(WatchLastSec / Self->Config.GetFixedTimestepSec()));
    Replay.FastUntilTick = (WatchTicks >= TickCount) ? 0u : TickCount - WatchTicks;

    core::Json Started{
        {"tick_count", TickCount},
        {"duration_sec", static_cast<f64>(TickCount) * Self->Config.GetFixedTimestepSec()},
        {"start_tick", Self->Stats.SimTicksExecuted},
        {"watch_from_tick", Self->Stats.SimTicksExecuted + Replay.FastUntilTick},
        {"warnings", std::move(Warnings)},
    };
    PLANA_LOG_INFO(Runtime, "Replaying {} ticks of '{}'", TickCount, Replay.Source);
    return Started;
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

core::Json Runtime::InspectReplay() const {
    const Impl::ReplayState& Replay = Self->Replay;
    const Impl::InputRecordingState& Recording = Self->Recording;
    const u64 RecordedTicks = Recording.StartPending ? 0u : Recording.Ticks.GetTickCount();
    return core::Json{
        {"phase", Replay.Phase},
        {"tick", Replay.NextTick},
        {"tick_count", Replay.Ticks.GetTickCount()},
        {"result", Replay.Result},
        {"recording",
         {
             {"start_tick", Recording.StartPending ? Self->Stats.SimTicksExecuted : Recording.StartTick},
             {"tick_count", RecordedTicks},
             {"duration_sec", static_cast<f64>(RecordedTicks) * Self->Config.GetFixedTimestepSec()},
             {"full", !Recording.StartPending && Recording.Ticks.IsFull()},
             {"unrepeated_changes", Recording.StartPending ? core::Json::MakeArray() : Recording.UnrepeatedChanges},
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
    for (; Replay.NextTuningChange < Replay.TuningChanges.Size(); ++Replay.NextTuningChange) {
        const core::Json& Change = Replay.TuningChanges[Replay.NextTuningChange];
        if (Change["tick"].AsU64().value_or(0) > Replay.NextTick) {
            break;
        }
        const std::string Domain = Change.StringOr("domain");
        std::string Problem;
        if (Change.Contains("replace")) {
            if (const core::Result<void> Replaced = ReplaceTuning(Domain, Change["replace"]); !Replaced) {
                Problem = Replaced.error().Message;
            }
        } else if (const core::Result<core::Json> Patched = PatchTuning(Domain, Change["patch"]); !Patched) {
            Problem = Patched.error().Message;
        }
        if (!Problem.empty()) {
            PLANA_LOG_WARN(Runtime, "Replay could not change tuning '{}': {}", Domain, Problem);
        }
    }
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
    Replay.Result = core::Json{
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
