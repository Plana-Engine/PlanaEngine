#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"

namespace plana::runtime {

namespace {

constexpr u64 ReplaySchemaVersion = 3;
constexpr f64 MaxRecordingSec = 3600.0;
constexpr u32 ReplayCatchUpTicksPerFrame = 600;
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

void CheckRecordedPrefabs(world::World& Target, const core::Json& Recording, core::Json& OutWarnings) {
    const core::Json* const Prefabs = Recording.Find("prefabs");
    if (Prefabs == nullptr || !Prefabs->IsObject()) {
        return;
    }
    for (const auto& [Path, RecordedHash] : Prefabs->Members()) {
        const std::string* const Recorded = RecordedHash.AsString();
        const auto Template = Target.GetPrefabs().GetOrLoad(Target, core::PrefabPath(Path));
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

core::Result<void> CheckReplayFields(const core::Json& Recording) {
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
    if (Recording.Contains("repeated_changes") && !Recording["repeated_changes"].IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "replay file: 'repeated_changes' must be an array");
    }
    return {};
}

[[nodiscard]] std::string_view PhaseText(ReplayPhase Phase) noexcept {
    switch (Phase) {
        case ReplayPhase::Idle:
            return "idle";
        case ReplayPhase::Playing:
            return "playing";
        case ReplayPhase::Rewinding:
            return "rewinding";
        case ReplayPhase::Finished:
            return "finished";
        case ReplayPhase::Stopped:
            return "stopped";
    }
    return "idle";
}

}  // namespace

std::string Runtime::ComputeSimulationStateHash() const {
    const world::World& SimWorld = Self->ActiveWorld;
    std::vector<std::string> PerFrameComponents = Self->Systems.GetStageWrites(world::SystemStage::FrameUpdate);
    for (std::string& Component : Self->Systems.GetStageWrites(world::SystemStage::Extract)) {
        PerFrameComponents.push_back(std::move(Component));
    }
    u64 Hash = 0xCBF29CE484222325ULL;
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        if (SimWorld.Has<world::FreeFlyCameraComponent>(Entity)) {
            continue;
        }
        core::Json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFilter::All);
        for (const std::string& Component : PerFrameComponents) {
            EntityJson["components"].Erase(Component);
        }
        const std::string Text = core::ToCompactJsonText(EntityJson);
        Hash = HashBytes(Hash, Text.data(), Text.size());
        const std::span<const core::Mat4> Pose = anim::FindModelSpaceMatrices(SimWorld, Entity);
        if (!Pose.empty()) {
            Hash = HashBytes(Hash, Pose.data(), Pose.size_bytes());
        }
    }
    if (!SimWorld.GetGameResources().empty()) {
        const std::string GameResourcesText =
            core::ToCompactJsonText(SimWorld.SerializeGameResources(core::FieldFilter::All));
        Hash = HashBytes(Hash, GameResourcesText.data(), GameResourcesText.size());
    }
    return std::format("fnv1a64:{:016x}", Hash);
}

void Runtime::BeginInputRecording() {
    Impl::InputRecordingState& Recording = Self->Recording;
    Recording.StartTick = Self->Stats.SimTicksExecuted;
    if (Self->Replay.Phase == ReplayPhase::Rewinding) {
        const core::Json& Timeline = Self->Rewind.Timeline;
        Recording.ScenePath = Timeline.StringOr("scene_path");
        Recording.StartScene = Timeline["start_scene"];
        Recording.StartInstanceEdits = Timeline["start_instance_edits"];
    } else {
        Recording.ScenePath = Self->WatchedSceneLogicalPath;
        core::Result<core::Json> StartScene = Self->SceneRootForEdits(Recording.ScenePath, Self->LastLoadedSceneText);
        if (!StartScene) {
            PLANA_LOG_ERROR("Input recording starts from an empty scene: {}", StartScene.error().Message);
            StartScene = Self->SceneRootForEdits({}, {});
        }
        Recording.StartScene = *std::move(StartScene);
        world::SceneEditSet Edits = Self->SceneEdits;
        Recording.StartInstanceEdits = world::TakeInstanceEdits(Self->ActiveWorld, Edits);
        if (const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Recording.StartScene); !Skipped.empty()) {
            PLANA_LOG_WARN(
                "Input recording leaves out edits of {} entities the scene file does not have",
                Skipped.size()
            );
        }
    }
    Recording.StartSave = Self->LoadedSave;
    Recording.StartUiScreens = core::Json::MakeArray();
    if (Self->Ui != nullptr) {
        for (const std::string& Path : Self->Ui->GetOpenScreens()) {
            Recording.StartUiScreens.PushBack(Path);
        }
    }
    Recording.Tuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : Self->ActiveWorld.GetTunings()) {
        Recording.Tuning[std::string(Slot.Name)] = world::TuningFileJson(Self->ActiveWorld, Slot.Name);
    }
    Recording.RepeatedChanges = core::Json::MakeArray();
    const core::Json WaitingRequests = Self->ActiveWorld.WaitingRequestsToJson();
    for (core::Json Request : WaitingRequests.Elements()) {
        Request["tick"] = 0u;
        Recording.RepeatedChanges.PushBack(std::move(Request));
    }
    const auto* const GameState = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>();
    Recording.StartGameState = GameState != nullptr ? GameState->Current : core::StringId{};
    Recording.WorldSeed = Self->ActiveWorld.GetDeterministicSeed();
    Recording.SceneEditRecordCount = Self->SceneEdits.GetRecordCount();
    Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
    Recording.UnrepeatedChanges = core::Json::MakeArray();
    const u64 MaxTicks = static_cast<u64>(std::ceil(MaxRecordingSec / Self->Config.GetFixedTimestepSec()));
    Recording.Ticks.Reset(MaxTicks);
    Recording.SimTimeSec = 0.0;
    Recording.Keyframes.clear();
    Recording.KeyframeEverySec = Impl::InputRecordingState{}.KeyframeEverySec;
}

void Runtime::RecordTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec) {
    Impl::InputRecordingState& Recording = Self->Recording;
    const bool PlayerInputSubmitted = std::exchange(Self->PlayerInputSubmitted, false);
    if (!Self->Replay.IsRunning() && SimDeltaSec > 0.0) {
        Self->Rewind = {};
    }
    if (SimDeltaSec > 0.0 && !Self->PlayStart.Started) {
        Self->PlayStart = Impl::PlayStartState{
            .Started = true,
            .ScenePath = Self->WatchedSceneLogicalPath,
            .Tick = Self->Stats.SimTicksExecuted,
        };
    }
    if (Recording.StartPending) {
        if (SimDeltaSec == 0.0) {
            return;
        }
        Self->Physics.ResetSimulationState();
        Recording.StartPending = false;
        if (Self->Config.InputRecording != InputRecordingMode::Off) {
            BeginInputRecording();
        }
    }
    if (Self->Config.InputRecording == InputRecordingMode::Off) {
        return;
    }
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
    if (PlayerInputSubmitted) {
        Changes.emplace_back("player_input");
    }
    for (std::string& Change : Changes) {
        if (Recording.UnrepeatedChanges.Size() < MaxUnrepeatedChanges) {
            Recording.UnrepeatedChanges.PushBack(
                core::Json{{"tick", Self->Stats.SimTicksExecuted}, {"change", std::move(Change)}}
            );
        }
    }
    if (Recording.Ticks.Append(Actions, SimDeltaSec)) {
        Recording.SimTimeSec += SimDeltaSec;
    }
}

void Runtime::RecordRepeatedChange(core::Json Change) {
    Impl::InputRecordingState& Recording = Self->Recording;
    if (Self->Config.InputRecording == InputRecordingMode::Off || Recording.StartPending) {
        return;
    }
    Change["tick"] = Recording.Ticks.GetTickCount();
    Recording.RepeatedChanges.PushBack(std::move(Change));
}

core::Result<core::Json> Runtime::BuildInputRecording() {
    if (Self->Config.InputRecording == InputRecordingMode::Off) {
        return core::Fail(core::ErrorCode::Refused, "this game does not record input (RuntimeConfig::InputRecording)");
    }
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
        {"start_save", Recording.StartSave},
        {"start_ui_screens", Recording.StartUiScreens},
        {"tuning", Recording.Tuning},
        {"world_seed", Recording.WorldSeed},
        {"start_game_state", Recording.StartGameState.GetText()},
        {"fixed_timestep_sec", Self->Config.GetFixedTimestepSec()},
        {"start_tick", Recording.StartTick},
        {"tick_count", Recording.Ticks.GetTickCount()},
        {"game_module", Module != nullptr ? std::string(Module->GetName()) : std::string()},
        {"end_state_hash", ComputeSimulationStateHash()},
        {"unrepeated_changes", Recording.UnrepeatedChanges},
        {"repeated_changes", Recording.RepeatedChanges},
        {"ticks", Recording.Ticks.ToJson(Self->Config.GetFixedTimestepSec())},
    };
    core::Json Prefabs = core::Json::MakeObject();
    for (const auto& [Path, Hash] : Self->ActiveWorld.GetPrefabs().ListContentHashes()) {
        Prefabs[Path] = std::format("{:016x}", Hash);
    }
    Recorded["prefabs"] = std::move(Prefabs);
    if (Recording.Ticks.IsFull()) {
        Recorded["truncated"] = true;
        Recorded["end_state_hash"] = "";
    }
    return Recorded;
}

core::Result<core::Json> Runtime::StartReplay(const core::Json& Recording, f64 WatchLastSec) {
    if (Self->Replay.Phase == ReplayPhase::Rewinding) {
        return core::Fail(core::ErrorCode::Refused, "a rewind is replaying its ticks; start the replay after it");
    }
    return StartReplayOf(Recording, WatchLastSec, std::nullopt);
}

core::Result<core::Json> Runtime::StartReplayOf(
    const core::Json& Recording,
    f64 WatchLastSec,
    std::optional<f64> RewindToSec
) {
    if (core::Result<void> Checked = CheckReplayFields(Recording); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const std::string ScenePath = *Recording["scene_path"].AsString();
    const std::string RecordedModule = (Recording.Contains("game_module") && Recording["game_module"].IsString())
        ? *Recording["game_module"].AsString()
        : std::string();
    const std::string ExpectedHash = (Recording.Contains("end_state_hash") && Recording["end_state_hash"].IsString())
        ? *Recording["end_state_hash"].AsString()
        : std::string();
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
    const bool Rewinding = RewindToSec.has_value();
    const u64 EndTick = Rewinding ? Ticks.CountTicksForSimTime(*RewindToSec) : Ticks.GetTickCount();

    core::Json Warnings = core::Json::MakeArray();
    const gameplay::IGameModule* Module = Self->Config.GameModule;
    const std::string ModuleName = Module != nullptr ? std::string(Module->GetName()) : std::string();
    if (RecordedModule != ModuleName) {
        Warnings.PushBack(
            std::format("recorded with game module '{}', this engine runs '{}'", RecordedModule, ModuleName)
        );
    }
    const core::Json* const RepeatedChanges = Recording.Find("repeated_changes");
    std::optional<gameplay::SaveGameContents> Save;
    const core::Json* const StartSave = Recording.Find("start_save");
    if (StartSave != nullptr && !StartSave->IsNull()) {
        const gameplay::SaveScope Scope =
            StartSave->Contains("scope") ? gameplay::SaveScope::FastRestart : gameplay::SaveScope::Game;
        core::Result<gameplay::SaveGameContents> Read =
            gameplay::SaveGameFromJson(*StartSave, Self->ActiveWorld, Scope);
        if (!Read) {
            return core::Fail(core::ErrorCode::InvalidData, "replay file: start_save: " + Read.error().Message);
        }
        for (const std::string& Dropped : Read->Dropped) {
            Warnings.PushBack(std::format("start_save: {}", Dropped));
        }
        Save = *std::move(Read);
    }
    CheckRecordedPrefabs(Self->ActiveWorld, Recording, Warnings);
    const core::Json& StartScene = Recording["start_scene"];
    world::SceneEditSet KeptEdits = Self->SceneEdits;
    if (const core::Result<void> Loaded = LoadSceneJson(
            ScenePath,
            StartScene,
            core::ToCanonicalJsonText(StartScene),
            Save.has_value() ? &*Save : nullptr,
            Recording["start_instance_edits"]
        );
        !Loaded) {
        Self->SceneEdits = std::move(KeptEdits);
        return core::Fail(
            core::ErrorCode::InvalidData,
            "replay file: start_scene with start_instance_edits: " + Loaded.error().Message
        );
    }
    for (const auto& [Domain, Snapshot] : Recording["tuning"].Members()) {
        if (const core::Result<void> Restored = ReplaceTuning(Domain, Snapshot); !Restored) {
            Warnings.PushBack(std::format("tuning '{}' was not restored: {}", Domain, Restored.error().Message));
        }
    }
    std::vector<std::string> StartUiScreens;
    if (const core::Json* const Screens = Recording.Find("start_ui_screens"); Screens != nullptr) {
        for (const core::Json& Path : Screens->Elements()) {
            StartUiScreens.push_back(Path.AsString() != nullptr ? *Path.AsString() : std::string());
        }
    }
    if (const core::Result<void> Restored = RestoreUiScreens(StartUiScreens); !Restored) {
        Warnings.PushBack(std::format("the open UI screens were not restored: {}", Restored.error().Message));
    }
    Self->LoadedSave = StartSave != nullptr ? *StartSave : core::Json{};
    if (Rewinding) {
        Self->SceneEdits = std::move(KeptEdits);
        Self->Rewind.SceneGeneration = Self->SceneGeneration;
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
    Replay.RepeatedChanges = RepeatedChanges != nullptr ? *RepeatedChanges : core::Json::MakeArray();
    Replay.NextRepeatedChange = 0;
    Replay.EndTick = EndTick;
    Replay.Phase = Rewinding ? ReplayPhase::Rewinding : ReplayPhase::Playing;
    Replay.NextTick = 0;
    Replay.Source = ScenePath;
    Replay.ExpectedStateHash = ExpectedHash;
    Replay.Result = core::Json::MakeObject();
    const u64 TickCount = EndTick;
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
    if (Rewinding) {
        Started["time_sec"] = Replay.Ticks.GetSimTimeSec(EndTick);
    } else {
        PLANA_LOG_INFO("Replaying {} ticks of '{}'", TickCount, Replay.Source);
    }
    return Started;
}

void Runtime::StopReplay() noexcept {
    if (Self->Replay.IsRunning()) {
        Self->Replay.Phase = ReplayPhase::Stopped;
    }
}

bool Runtime::IsReplayActive() const noexcept {
    return Self->Replay.IsRunning();
}

core::Json Runtime::InspectReplay() const {
    const Impl::ReplayState& Replay = Self->Replay;
    const Impl::InputRecordingState& Recording = Self->Recording;
    const u64 RecordedTicks = Recording.StartPending ? 0u : Recording.Ticks.GetTickCount();
    return core::Json{
        {"phase", PhaseText(Replay.Phase)},
        {"tick", Replay.NextTick},
        {"tick_count", Replay.EndTick},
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
    const u64 Remaining = Replay.EndTick - std::min(Replay.NextTick, Replay.EndTick);
    if (IsReplayCatchingUp()) {
        const u64 CatchUp = std::min<u64>(Replay.FastUntilTick - Replay.NextTick, ReplayCatchUpTicksPerFrame);
        return static_cast<u32>(CatchUp);
    }
    return static_cast<u32>(std::min<u64>(SteppedTicks, Remaining));
}

void Runtime::ReadReplayTick(platform::ResolvedInputActions& InOutActions, f64& OutSimDeltaSec) {
    Impl::ReplayState& Replay = Self->Replay;
    for (; Replay.NextRepeatedChange < Replay.RepeatedChanges.Size(); ++Replay.NextRepeatedChange) {
        const core::Json& Change = Replay.RepeatedChanges[Replay.NextRepeatedChange];
        if (Change["tick"].AsU64().value_or(0) > Replay.NextTick) {
            break;
        }
        if (Change.Contains("request")) {
            const std::string TypeName = Change.StringOr("request");
            if (const core::Result<void> Sent = SendRequestJson(TypeName, Change["fields"]); !Sent) {
                PLANA_LOG_WARN("Replay could not send request '{}': {}", TypeName, Sent.error().Message);
            }
            continue;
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
            PLANA_LOG_WARN("Replay could not change tuning '{}': {}", Domain, Problem);
        }
    }
    Replay.Ticks.ReadTick(Replay.NextTick, InOutActions, OutSimDeltaSec);
    ++Replay.NextTick;
}

void Runtime::FinishReplayIfDone() {
    Impl::ReplayState& Replay = Self->Replay;
    if (!Replay.IsRunning() || Replay.NextTick < Replay.EndTick) {
        return;
    }
    const bool Rewound = Replay.Phase == ReplayPhase::Rewinding;
    Replay.Phase = ReplayPhase::Finished;
    Self->SimulationPaused = true;
    Self->PendingSimulationSteps = 0;
    if (Rewound) {
        Impl::InputRecordingState& Recording = Self->Recording;
        for (const std::shared_ptr<const Impl::Keyframe>& Kept : Self->Rewind.Keyframes) {
            if (Kept->Tick <= Replay.EndTick &&
                (Recording.Keyframes.empty() || Recording.Keyframes.back()->Tick < Kept->Tick)) {
                Recording.Keyframes.push_back(Kept);
            }
        }
        Recording.KeyframeEverySec = Self->Rewind.KeyframeEverySec;
        Replay.Result = core::Json{{"end_tick", Self->Stats.SimTicksExecuted}};
        PLANA_LOG_INFO("Rewound to {:.2f} s of game time", Replay.Ticks.GetSimTimeSec(Replay.EndTick));
        return;
    }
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
    PLANA_LOG_INFO(
        "Replay finished at tick {}: state {}",
        Self->Stats.SimTicksExecuted,
        Replay.ExpectedStateHash.empty()               ? "not compared"
            : (ActualHash == Replay.ExpectedStateHash) ? "matches the recording"
                                                       : "differs from the recording"
    );
}

core::Result<core::Json> Runtime::RewindTo(f64 SimTimeSec) {
    if (Self->Replay.Phase == ReplayPhase::Playing) {
        return core::Fail(core::ErrorCode::Refused, "a replay is playing; rewind after it ends or stops");
    }
    if (!HasRewindTimeline()) {
        const Impl::InputRecordingState& Recording = Self->Recording;
        const f64 PlayedSec =
            Recording.StartPending ? 0.0 : Recording.Ticks.GetSimTimeSec(Recording.Ticks.GetTickCount());
        core::Result<core::Json> Built = BuildInputRecording();
        if (!Built || PlayedSec <= 0.0) {
            return core::Fail(
                core::ErrorCode::Refused,
                "nothing to rewind: no game time has passed since the scene started"
            );
        }
        Self->Rewind = Impl::RewindState{
            .Timeline = *std::move(Built),
            .Ticks = Recording.Ticks,
            .Keyframes = Recording.Keyframes,
            .KeyframeEverySec = Recording.KeyframeEverySec,
            .LengthSec = PlayedSec,
            .SceneGeneration = Self->SceneGeneration,
        };
    }
    const f64 TargetSec = std::clamp(SimTimeSec, 0.0, Self->Rewind.LengthSec);
    if (core::Result<core::Json> FromKeyframe = RewindFromKeyframe(TargetSec); FromKeyframe) {
        (*FromKeyframe)["length_sec"] = Self->Rewind.LengthSec;
        return FromKeyframe;
    }
    const core::Json Timeline = Self->Rewind.Timeline;
    core::Result<core::Json> Started = StartReplayOf(Timeline, 0.0, TargetSec);
    if (!Started) {
        Self->Rewind = {};
        return Started;
    }
    (*Started)["length_sec"] = Self->Rewind.LengthSec;
    return Started;
}

RewindTimeline Runtime::GetRewindTimeline() const {
    const Impl::InputRecordingState& Recording = Self->Recording;
    const Impl::ReplayState& Replay = Self->Replay;
    const f64 PlayedSec = Recording.StartPending ? 0.0 : Recording.Ticks.GetSimTimeSec(Recording.Ticks.GetTickCount());
    const bool Seeking = Replay.Phase == ReplayPhase::Rewinding;
    return RewindTimeline{
        .LengthSec = HasRewindTimeline() ? std::max(Self->Rewind.LengthSec, PlayedSec) : PlayedSec,
        .CurrentSec = Seeking ? Replay.Ticks.GetSimTimeSec(Replay.EndTick) : PlayedSec,
        .Seeking = Seeking,
    };
}

RecordedPlay Runtime::DescribeRecordedPlay() const {
    const Impl::InputRecordingState& Recording = Self->Recording;
    const bool OnTimeline = HasRewindTimeline();
    if (!OnTimeline && Recording.StartPending) {
        return {};
    }
    const InputTickLog& Ticks = OnTimeline ? Self->Rewind.Ticks : Recording.Ticks;
    const core::Json& Repeated = OnTimeline ? Self->Rewind.Timeline["repeated_changes"] : Recording.RepeatedChanges;
    const core::Json& Unrepeated =
        OnTimeline ? Self->Rewind.Timeline["unrepeated_changes"] : Recording.UnrepeatedChanges;
    const u64 StartTick = OnTimeline ? Self->Rewind.Timeline["start_tick"].AsU64().value_or(0) : Recording.StartTick;
    RecordedPlay Play{
        .LengthSec = Ticks.GetSimTimeSec(Ticks.GetTickCount()),
        .Inputs = Ticks.ListActionSpans(),
    };
    for (const core::Json& Change : Repeated.Elements()) {
        const std::string Label = Change.Contains("request") ? std::format("request {}", Change.StringOr("request"))
                                                             : std::format("tuning {}", Change.StringOr("domain"));
        Play.Changes.push_back(
            RecordedChange{.TimeSec = Ticks.GetSimTimeSec(Change["tick"].AsU64().value_or(0)), .Label = Label}
        );
    }
    for (const core::Json& Change : Unrepeated.Elements()) {
        const u64 Tick = Change["tick"].AsU64().value_or(StartTick);
        Play.Changes.push_back(
            RecordedChange{
                .TimeSec = Ticks.GetSimTimeSec(Tick > StartTick ? Tick - StartTick : 0u),
                .Label = std::format("{} (not replayed)", Change.StringOr("change")),
            }
        );
    }
    std::ranges::stable_sort(Play.Changes, {}, &RecordedChange::TimeSec);
    return Play;
}

bool Runtime::HasRewindTimeline() const noexcept {
    return Self->Rewind.Timeline.IsObject() && Self->Rewind.SceneGeneration == Self->SceneGeneration;
}

}  // namespace plana::runtime
