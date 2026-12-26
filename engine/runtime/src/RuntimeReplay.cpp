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
#include "plana/core/PathText.h"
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

void WarnAboutChangedPrefabs(world::World& Target, const core::Json& RecordedHashes, core::Json& OutWarnings) {
    for (const auto& [Path, RecordedHash] : RecordedHashes.Members()) {
        const auto Template = Target.GetPrefabs().GetOrLoad(Target, core::PrefabPath(core::PathText{Path}));
        if (!Template) {
            OutWarnings.PushBack(std::format("prefab '{}' cannot be read now: {}", Path, Template.error().Message));
        } else if (RecordedHash != std::format("{:016x}", (*Template)->ContentHash)) {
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
    std::unreachable();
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

namespace {

[[nodiscard]] core::Json AllTuningToJson(const world::World& Source) {
    core::Json Tuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : Source.GetTunings()) {
        Tuning[std::string(Slot.Name)] = world::TuningFileJson(Source, Slot.Name);
    }
    return Tuning;
}

}  // namespace

RecordedStart Runtime::CaptureRecordedStart() const {
    const world::World& StartWorld = Self->ActiveWorld;
    RecordedStart Start{
        .SimTick = Self->Stats.SimTicksExecuted,
        .ScenePath = Self->WatchedSceneLogicalPath,
        .Save = Self->LoadedSave,
        .WorldSeed = StartWorld.GetDeterministicSeed(),
        .LocalPlayers = Self->LocalPlayers,
    };
    core::Result<core::Json> Scene = Self->SceneRootForEdits(Start.ScenePath, Self->LastLoadedSceneText);
    if (!Scene) {
        PLANA_LOG_ERROR("Input recording starts from an empty scene: {}", Scene.error().Message);
        Scene = Self->SceneRootForEdits({}, {});
    }
    world::EditedScene Edited = world::PutEditsIntoScene(StartWorld, Self->Vfs, *std::move(Scene), Self->SceneEdits);
    Start.Scene = std::move(Edited.Scene);
    Start.InstanceEdits = std::move(Edited.InstanceEdits);
    if (!Edited.Skipped.empty()) {
        PLANA_LOG_WARN(
            "Input recording leaves out edits of {} entities the scene file does not have",
            Edited.Skipped.size()
        );
    }
    Start.UiScreens = Self->Ui->GetOpenScreens();
    Start.Tuning = AllTuningToJson(StartWorld);
    if (const auto* const GameState = StartWorld.TryGetResource<gameplay::GameStateResource>()) {
        Start.GameState = GameState->Current;
        Start.GamePause = GameState->Pause;
    }
    if (const auto* const SaveSlots = StartWorld.TryGetResource<gameplay::SaveSlotsResource>()) {
        Start.SaveSlots = SaveSlots->Slots;
    }
    Start.KeptResources = StartWorld.SerializeResourcesKeptAcrossScenes();
    return Start;
}

void Runtime::BeginInputRecording() {
    const gameplay::IGameModule* const Module = Self->GameModule;
    const f64 TimestepSec = Self->Config.GetFixedTimestepSec();
    Impl::InputRecordingState& Recording = Self->Recording;
    Recording = Impl::InputRecordingState{
        .StartPending = false,
        .Recorded =
            {
                .Start = Self->Replay.IsRunning() ? Self->Replay.Recorded->Start : CaptureRecordedStart(),
                .FixedTimestepSec = TimestepSec,
                .GameModule = Module != nullptr ? std::string(Module->GetName()) : std::string(),
            },
        .SceneEditRecordCount = Self->SceneEdits.GetRecordCount(),
        .HotReloadEvents = Self->Stats.HotReloadEventsApplied,
    };
    const u64 MaxTicks = static_cast<u64>(std::ceil(MaxRecordingSec / TimestepSec));
    Recording.Recorded.Ticks.Reset(MaxTicks);
    Recording.Recorded.OtherPlayerTicks.Reset(MaxTicks);
    const core::Json WaitingRequests = Self->ActiveWorld.WaitingRequestsToJson();
    for (const core::Json& Request : WaitingRequests.Elements()) {
        Recording.Recorded.RepeatedChanges.push_back(
            {.What = RepeatedChange::Kind::Request, .Name = Request.StringOr("request"), .Value = Request["fields"]}
        );
    }
}

void Runtime::Impl::NoteUnrepeatedChange(std::string_view What) {
    std::vector<UnrepeatedChange>& Changes = Recording.Recorded.UnrepeatedChanges;
    if (Changes.size() < MaxUnrepeatedChanges) {
        Changes.push_back({.SimTick = Stats.SimTicksExecuted, .What = std::string(What)});
    }
}

void Runtime::RecordTickInput(const gameplay::PlayerInputs& Inputs, f64 SimDeltaSec) {
    Impl::InputRecordingState& Recording = Self->Recording;
    const bool PlayerInputSubmitted = std::exchange(Self->PlayerInputSubmitted, false);
    if (!Self->Replay.IsRunning() && SimDeltaSec > 0.0) {
        Self->Rewind = {};
        if (std::exchange(Self->SaveSlotsAreRecorded, false)) {
            SendSaveSlotsUpdate({});
        }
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
    PlayRecording& Recorded = Recording.Recorded;
    if (Recording.SceneEditRecordCount != Self->SceneEdits.GetRecordCount()) {
        Recording.SceneEditRecordCount = Self->SceneEdits.GetRecordCount();
        Self->NoteUnrepeatedChange("scene_edit");
    }
    if (Recording.HotReloadEvents != Self->Stats.HotReloadEventsApplied) {
        Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
        Self->NoteUnrepeatedChange("hot_reload");
    }
    if (PlayerInputSubmitted) {
        Self->NoteUnrepeatedChange("player_input");
    }
    if (Recorded.Ticks.Append(Inputs.Slots[0], SimDeltaSec)) {
        Recorded.OtherPlayerTicks.Append(Inputs, SimDeltaSec);
        Recording.SimTimeSec += SimDeltaSec;
    } else {
        Recording.LeftOutSec += SimDeltaSec;
    }
}

void Runtime::RecordRepeatedChange(RepeatedChange Change) {
    if (Self->Config.InputRecording == InputRecordingMode::Off || Self->Recording.StartPending) {
        return;
    }
    PlayRecording& Recorded = Self->Recording.Recorded;
    Change.RecordingTick = Recorded.Ticks.GetTickCount();
    Recorded.RepeatedChanges.push_back(std::move(Change));
}

core::Result<PlayRecording> Runtime::FinishRecording() const {
    if (Self->Config.InputRecording == InputRecordingMode::Off) {
        return core::Fail(core::ErrorCode::Refused, "this game does not record input (RuntimeConfig::InputRecording)");
    }
    if (Self->Recording.StartPending || Self->Recording.Recorded.Ticks.GetTickCount() == 0) {
        return core::Fail(core::ErrorCode::Refused, "nothing recorded yet: no tick has run since the scene started");
    }
    PlayRecording Finished = Self->Recording.Recorded;
    Finished.EndStateHash = Finished.Ticks.IsFull() ? std::string() : ComputeSimulationStateHash();
    for (const auto& [Path, Hash] : Self->ActiveWorld.GetPrefabs().ListContentHashes()) {
        Finished.PrefabHashes[Path] = std::format("{:016x}", Hash);
    }
    return Finished;
}

core::Result<core::Json> Runtime::BuildInputRecording() const {
    const core::Result<PlayRecording> Finished = FinishRecording();
    if (!Finished) {
        return core::Fail(Finished.error());
    }
    return Finished->ToJson();
}

core::Result<core::Json> Runtime::StartReplay(const core::Json& Recording, f64 WatchLastSec) {
    if (Self->Replay.Phase == ReplayPhase::Rewinding) {
        return core::Fail(core::ErrorCode::Refused, "a rewind is replaying its ticks; start the replay after it");
    }
    core::Result<PlayRecording> Read = PlayRecording::FromJson(Recording);
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    const f64 TimestepSec = Self->Config.GetFixedTimestepSec();
    if (!SameBits(Read->FixedTimestepSec, TimestepSec)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "replay file: recorded at {:.4g} ticks a second, this game runs {} (fixed_tick_hz); replay it in a "
                "game with the same tick rate (--tick-rate in development builds)",
                Read->FixedTimestepSec > 0.0 ? 1.0 / Read->FixedTimestepSec : 0.0,
                Self->Config.Project.FixedTickHz
            )
        );
    }
    const auto Recorded = std::make_shared<const PlayRecording>(*std::move(Read));
    core::Result<core::Json> Warnings = RestoreRecordedStart(*Recorded);
    if (!Warnings) {
        return Warnings;
    }
    const u64 TickCount = Recorded->Ticks.GetTickCount();
    const u64 WatchTicks = WatchLastSec < 0.0 ? TickCount : static_cast<u64>(std::llround(WatchLastSec / TimestepSec));
    Self->Replay = Impl::ReplayState{
        .Phase = ReplayPhase::Playing,
        .Recorded = Recorded,
        .FastUntilTick = TickCount - std::min(WatchTicks, TickCount),
        .EndTick = TickCount,
    };
    core::Json Started = StartReplayTicks();
    Started["duration_sec"] = static_cast<f64>(TickCount) * TimestepSec;
    Started["warnings"] = *std::move(Warnings);
    PLANA_LOG_INFO("Replaying {} ticks of '{}'", TickCount, Recorded->Start.ScenePath);
    return Started;
}

core::Json Runtime::StartReplayTicks() {
    Impl::ReplayState& Replay = Self->Replay;
    Self->SimulationPaused = false;
    Self->PendingSimulationSteps = 0;
    Self->SaveSlotsAreRecorded = true;
    if (Replay.NextTick == 0) {
        // The requests that waited when the recording began are part of its start, also when no tick is replayed.
        RepeatDueChanges();
    }
    return core::Json{
        {"tick_count", Replay.EndTick - Replay.NextTick},
        {"start_tick", Self->Stats.SimTicksExecuted},
        {"watch_from_tick", Self->Stats.SimTicksExecuted + (Replay.FastUntilTick - Replay.NextTick)},
    };
}

core::Result<core::Json> Runtime::RestoreRecordedStart(const PlayRecording& Recording) {
    const RecordedStart& Start = Recording.Start;
    core::Json Warnings = core::Json::MakeArray();
    const gameplay::IGameModule* const Module = Self->GameModule;
    const std::string ModuleName = Module != nullptr ? std::string(Module->GetName()) : std::string();
    if (Recording.GameModule != ModuleName) {
        Warnings.PushBack(
            std::format("recorded with game module '{}', this engine runs '{}'", Recording.GameModule, ModuleName)
        );
    }
    if (!Recording.UnrepeatedChanges.empty()) {
        Warnings.PushBack(
            std::format(
                "{} change(s) were made while recording (see unrepeated_changes); the replay does not repeat them and "
                "may end differently",
                Recording.UnrepeatedChanges.size()
            )
        );
    }
    std::optional<gameplay::SaveGameContents> Save;
    if (!Start.Save.IsNull()) {
        const gameplay::SaveScope Scope =
            Start.Save.Contains("scope") ? gameplay::SaveScope::FastRestart : gameplay::SaveScope::Game;
        core::Result<gameplay::SaveGameContents> Read =
            gameplay::SaveGameFromJson(Start.Save, Self->ActiveWorld, Scope);
        if (!Read) {
            return core::Fail(std::move(Read).error().WithContext("replay file: start_save"));
        }
        for (const std::string& Dropped : Read->Dropped) {
            Warnings.PushBack(std::format("start_save: {}", Dropped));
        }
        Save = *std::move(Read);
    }
    const core::Result<std::vector<world::GameResourceSetter>> KeptResources =
        Self->ActiveWorld.ReadGameResources(Start.KeptResources, core::FieldFilter::All);
    if (!KeptResources) {
        return core::Fail(KeptResources.error().WithContext("replay file: start_kept_resources"));
    }
    WarnAboutChangedPrefabs(Self->ActiveWorld, Recording.PrefabHashes, Warnings);

    // The scene load joins this many players, in the order the recorded play had them.
    const u32 KeptLocalPlayers = std::exchange(Self->LocalPlayers, Start.LocalPlayers);
    if (core::Result<void> Loaded = ReplaceWorldFromSceneJson(
            Start.ScenePath,
            Start.Scene,
            core::ToCanonicalJsonText(Start.Scene),
            Save.has_value() ? &*Save : nullptr,
            Start.InstanceEdits
        );
        !Loaded) {
        Self->LocalPlayers = KeptLocalPlayers;
        return core::Fail(std::move(Loaded).error().WithContext("replay file: start_scene with start_instance_edits"));
    }
    Self->Sounds.Release(Self->Audio);
    SetLocalPlayers(Start.LocalPlayers);
    Self->LoadedSave = Start.Save;
    for (const world::GameResourceSetter& Set : *KeptResources) {
        Set(Self->ActiveWorld);
    }
    Self->ActiveWorld.SetResource(gameplay::SaveSlotsResource{.Slots = Start.SaveSlots});
    for (const auto& [Domain, Snapshot] : Start.Tuning.Members()) {
        if (const core::Result<void> Restored = ReplaceTuning(Domain, Snapshot); !Restored) {
            Warnings.PushBack(std::format("tuning '{}' was not restored: {}", Domain, Restored.error().Message));
        }
    }
    if (const core::Result<void> Restored = RestoreUiScreens(Start.UiScreens); !Restored) {
        Warnings.PushBack(std::format("the open UI screens were not restored: {}", Restored.error().Message));
    }
    if (auto* const GameState = Self->ActiveWorld.TryGetResource<gameplay::GameStateResource>()) {
        GameState->Current = Start.GameState;
        GameState->Exited = {};
        GameState->Entered = {};
        GameState->Pause = Start.GamePause;
        GameState->PauseExited = {};
        GameState->PauseEntered = {};
    }
    if (Self->ActiveWorld.GetDeterministicSeed() != Start.WorldSeed) {
        Self->SetRandomSeed(Start.WorldSeed);
    }
    Self->Stats.SimTicksExecuted = Start.SimTick;
    return Warnings;
}

void Runtime::StopReplay() noexcept {
    if (Self->Replay.IsRunning()) {
        Self->Replay.Phase = ReplayPhase::Stopped;
        RestoreLiveTuning(std::exchange(Self->Replay.LiveTuning, core::Json::MakeObject()));
    }
}

void Runtime::RestoreLiveTuning(const core::Json& LiveTuning) {
    for (const auto& [Domain, Values] : LiveTuning.Members()) {
        if (world::TuningFileJson(Self->ActiveWorld, Domain) == Values) {
            continue;
        }
        if (const core::Result<void> Restored = ReplaceTuning(Domain, Values); !Restored) {
            PLANA_LOG_WARN("Tuning '{}' keeps its rewound values: {}", Domain, Restored.error().Message);
        }
    }
}

bool Runtime::IsReplayActive() const noexcept {
    return Self->Replay.IsRunning();
}

core::Json Runtime::InspectReplay() const {
    const Impl::ReplayState& Replay = Self->Replay;
    core::Json Recording{
        {"start_tick", Self->Stats.SimTicksExecuted},
        {"tick_count", 0u},
        {"duration_sec", 0.0},
        {"full", false},
        {"unrepeated_changes", core::Json::MakeArray()},
    };
    if (!Self->Recording.StartPending) {
        const PlayRecording& Recorded = Self->Recording.Recorded;
        const u64 TickCount = Recorded.Ticks.GetTickCount();
        Recording = core::Json{
            {"start_tick", Recorded.Start.SimTick},
            {"tick_count", TickCount},
            {"duration_sec", static_cast<f64>(TickCount) * Self->Config.GetFixedTimestepSec()},
            {"full", Recorded.Ticks.IsFull()},
            {"unrepeated_changes", UnrepeatedChangesToJson(Recorded.UnrepeatedChanges)},
        };
    }
    return core::Json{
        {"phase", PhaseText(Replay.Phase)},
        {"tick", Replay.NextTick},
        {"tick_count", Replay.EndTick},
        {"result", Replay.Result},
        {"recording", std::move(Recording)},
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

void Runtime::RepeatChange(const RepeatedChange& Change) {
    const auto Repeat = [&]() -> core::Result<void> {
        switch (Change.What) {
            case RepeatedChange::Kind::Request:
                return SendRecordedRequest(Change.Name, Change.Value);
            case RepeatedChange::Kind::TuningReplace:
            case RepeatedChange::Kind::TuningPatch:
                return WriteTuning(Change);
        }
        std::unreachable();
    };
    if (const core::Result<void> Repeated = Repeat(); !Repeated) {
        PLANA_LOG_WARN(
            "Replay could not repeat {} '{}': {}",
            Change.What == RepeatedChange::Kind::Request ? "request" : "the change of tuning",
            Change.Name,
            Repeated.error().Message
        );
    }
}

void Runtime::RepeatSaveSlotAnswers() {
    Impl::ReplayState& Replay = Self->Replay;
    const std::vector<RepeatedChange>& Changes = Replay.Recorded->RepeatedChanges;
    while (Replay.NextRepeatedChange < Changes.size()) {
        const RepeatedChange& Next = Changes[Replay.NextRepeatedChange];
        if (Next.RecordingTick > Replay.NextTick || Next.What != RepeatedChange::Kind::Request ||
            Next.Name != gameplay::SaveSlotsUpdateRequest::DescribeType().Name) {
            return;
        }
        RepeatChange(Next);
        ++Replay.NextRepeatedChange;
    }
}

void Runtime::RepeatDueChanges() {
    Impl::ReplayState& Replay = Self->Replay;
    const std::vector<RepeatedChange>& Changes = Replay.Recorded->RepeatedChanges;
    while (Replay.NextRepeatedChange < Changes.size() &&
           Changes[Replay.NextRepeatedChange].RecordingTick <= Replay.NextTick) {
        RepeatChange(Changes[Replay.NextRepeatedChange]);
        ++Replay.NextRepeatedChange;
    }
}

void Runtime::ReadReplayTick(gameplay::PlayerInputs& InOutInputs, f64& OutSimDeltaSec) {
    Impl::ReplayState& Replay = Self->Replay;
    RepeatDueChanges();
    Replay.Recorded->Ticks.ReadTick(Replay.NextTick, InOutInputs.Slots[0], OutSimDeltaSec);
    Replay.Recorded->OtherPlayerTicks.ReadTick(Replay.NextTick, InOutInputs);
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
        RestoreLiveTuning(std::exchange(Replay.LiveTuning, core::Json::MakeObject()));
        if (const core::Result<void> Put = PutLaterEditsIntoWorld(Replay.Recorded->Start); !Put) {
            PLANA_LOG_WARN("The rewound world lacks the edits made since the play began: {}", Put.error().Message);
        }
        Replay.Result = core::Json{{"end_tick", Self->Stats.SimTicksExecuted}};
        PLANA_LOG_INFO("Rewound to {:.2f} s of game time", Replay.Recorded->Ticks.GetSimTimeSec(Replay.EndTick));
        return;
    }
    const std::string& ExpectedHash = Replay.Recorded->EndStateHash;
    const std::string ActualHash = ComputeSimulationStateHash();
    const bool Matches = ActualHash == ExpectedHash;
    Replay.Result = core::Json{
        {"end_tick", Self->Stats.SimTicksExecuted},
        {"expected_state_hash", ExpectedHash},
        {"actual_state_hash", ActualHash},
        {"matches", ExpectedHash.empty() ? core::Json{} : core::Json(Matches)},
    };
    std::string_view Outcome = Matches ? "matches the recording" : "differs from the recording";
    if (ExpectedHash.empty()) {
        Outcome = "not compared";
    }
    PLANA_LOG_INFO("Replay finished at tick {}: state {}", Self->Stats.SimTicksExecuted, Outcome);
}

core::Result<void> Runtime::PutLaterEditsIntoWorld(const RecordedStart& Start) {
    const core::Result<world::EditedScene> Now = Self->ReadEditedScene(Self->SceneEdits);
    if (!Now) {
        return core::Fail(Now.error());
    }
    if (Now->Scene == Start.Scene && Now->InstanceEdits.ToJson() == Start.InstanceEdits.ToJson()) {
        return {};
    }
    // Replaying from the start does not make these edits.
    Self->NoteUnrepeatedChange("scene_edit");
    return Self->ApplySceneDifference(
        {.Scene = Start.Scene, .InstanceEdits = Start.InstanceEdits, .Skipped = {}},
        *Now
    );
}

core::Result<core::Json> Runtime::RewindTo(f64 SimTimeSec) {
    if (Self->Replay.Phase == ReplayPhase::Playing) {
        return core::Fail(core::ErrorCode::Refused, "a replay is playing; rewind after it ends or stops");
    }
    if (!HasRewindTimeline()) {
        const f64 PlayedSec = Self->Recording.GetPlayedSec();
        core::Result<PlayRecording> Finished = FinishRecording();
        if (!Finished || PlayedSec <= 0.0) {
            return core::Fail(
                core::ErrorCode::Refused,
                "nothing to rewind: no game time has passed since the scene started"
            );
        }
        Self->Rewind = Impl::RewindState{
            .Recorded = std::make_shared<const PlayRecording>(*std::move(Finished)),
            .Keyframes = Self->Recording.Keyframes,
            .KeyframeEverySec = Self->Recording.KeyframeEverySec,
            .LengthSec = PlayedSec,
            .SceneGeneration = Self->SceneGeneration,
        };
    }
    const std::shared_ptr<const PlayRecording> Recorded = Self->Rewind.Recorded;
    const f64 RecordedSec = Recorded->Ticks.GetSimTimeSec(Recorded->Ticks.GetTickCount());
    const f64 WantedSec = std::clamp(SimTimeSec, 0.0, Self->Rewind.LengthSec);
    if (Recorded->Ticks.IsFull() && WantedSec > RecordedSec) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("only the first {:.0f} s of this play were recorded; rewind to a time in them", RecordedSec)
        );
    }
    const u64 EndTick = Recorded->Ticks.CountTicksForSimTime(WantedSec);
    Impl::ReplayState Rewinding{
        .Phase = ReplayPhase::Rewinding,
        .Recorded = Recorded,
        .FastUntilTick = EndTick,
        .EndTick = EndTick,
        .LiveTuning =
            Self->Replay.Phase == ReplayPhase::Rewinding ? Self->Replay.LiveTuning : AllTuningToJson(Self->ActiveWorld),
    };
    core::Json Warnings = core::Json::MakeArray();
    const std::optional<usize> KeyframeIndex = RestoreKeyframeBefore(EndTick);
    if (KeyframeIndex.has_value()) {
        const Impl::Keyframe& From = *Self->Rewind.Keyframes[*KeyframeIndex];
        Rewinding.NextTick = From.Tick;
        Rewinding.NextRepeatedChange = From.RepeatedChanges;
    } else {
        world::SceneEditSet KeptEdits = Self->SceneEdits;
        std::string KeptSceneText = Self->LastLoadedSceneText;
        core::Result<core::Json> Restored = RestoreRecordedStart(*Recorded);
        Self->SceneEdits = std::move(KeptEdits);
        Self->LastLoadedSceneText = std::move(KeptSceneText);
        if (!Restored) {
            Self->Rewind = {};
            RestoreLiveTuning(Rewinding.LiveTuning);
            return Restored;
        }
        Warnings = *std::move(Restored);
        Self->Rewind.SceneGeneration = Self->SceneGeneration;
    }
    const f64 StartSec = Recorded->Ticks.GetSimTimeSec(Rewinding.NextTick);
    const f64 EndSec = Recorded->Ticks.GetSimTimeSec(EndTick);
    Self->Replay = std::move(Rewinding);
    core::Json Started = StartReplayTicks();
    Started["duration_sec"] = EndSec - StartSec;
    Started["time_sec"] = EndSec;
    Started["length_sec"] = Self->Rewind.LengthSec;
    Started["warnings"] = std::move(Warnings);
    if (KeyframeIndex.has_value()) {
        Started["from_keyframe_sec"] = StartSec;
    }
    return Started;
}

RewindTimeline Runtime::GetRewindTimeline() const {
    const Impl::ReplayState& Replay = Self->Replay;
    const f64 PlayedSec = Self->Recording.GetPlayedSec();
    const bool Seeking = Replay.Phase == ReplayPhase::Rewinding;
    const f64 CurrentSec = Seeking ? Replay.Recorded->Ticks.GetSimTimeSec(Replay.EndTick) : PlayedSec;
    const PlayRecording* const Timeline = HasRewindTimeline() ? Self->Rewind.Recorded.get() : nullptr;
    const InputTickLog& Ticks = Timeline != nullptr ? Timeline->Ticks : Self->Recording.Recorded.Ticks;
    return RewindTimeline{
        .LengthSec = Timeline != nullptr ? std::max(Self->Rewind.LengthSec, PlayedSec) : PlayedSec,
        .CurrentSec = CurrentSec,
        .PreviousTickSec = Ticks.FindPreviousTickSec(CurrentSec),
        .NextTickSec = Ticks.FindNextTickSec(CurrentSec),
        .Seeking = Seeking,
    };
}

RecordedPlay Runtime::DescribeRecordedPlay() const {
    const bool OnTimeline = HasRewindTimeline();
    if (!OnTimeline && Self->Recording.StartPending) {
        return {};
    }
    const PlayRecording& Recorded = OnTimeline ? *Self->Rewind.Recorded : Self->Recording.Recorded;
    const InputTickLog& Ticks = Recorded.Ticks;
    RecordedPlay Play{
        .LengthSec = Ticks.GetSimTimeSec(Ticks.GetTickCount()),
        .Inputs = Ticks.ListActionSpans(),
    };
    for (const RepeatedChange& Change : Recorded.RepeatedChanges) {
        const std::string_view What = Change.What == RepeatedChange::Kind::Request ? "request" : "tuning";
        Play.Changes.push_back(
            {.TimeSec = Ticks.GetSimTimeSec(Change.RecordingTick), .Label = std::format("{} {}", What, Change.Name)}
        );
    }
    for (const UnrepeatedChange& Change : Recorded.UnrepeatedChanges) {
        const u64 RecordingTick = Change.SimTick - std::min(Change.SimTick, Recorded.Start.SimTick);
        Play.Changes.push_back(
            {.TimeSec = Ticks.GetSimTimeSec(RecordingTick), .Label = std::format("{} (not replayed)", Change.What)}
        );
    }
    std::ranges::stable_sort(Play.Changes, {}, &RecordedChange::TimeSec);
    return Play;
}

bool Runtime::HasRewindTimeline() const noexcept {
    return Self->Rewind.Recorded != nullptr && Self->Rewind.SceneGeneration == Self->SceneGeneration;
}

}  // namespace plana::runtime
