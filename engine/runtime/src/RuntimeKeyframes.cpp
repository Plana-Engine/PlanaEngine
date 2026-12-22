// Rewind keyframes: every few seconds of a recorded play the runtime saves everything the next tick reads, so a
// rewind restores the nearest one before the target and replays only the ticks after it. The result is the same as
// replaying from the scene start, which stays the way back when no keyframe fits.

#include <format>
#include <memory>
#include <string>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SequencePlayer.h"

namespace plana::runtime {

namespace {

// Past this many keyframes every other one is dropped and the spacing doubles, so a long play keeps a bounded count.
constexpr usize MaxKeyframes = 32;

}  // namespace

void Runtime::CaptureKeyframeIfDue() {
    Impl::InputRecordingState& Recording = Self->Recording;
    // A keyframe after an unrepeated change would hold what replaying from the scene start can't reproduce.
    if (!Self->Config.KeepRewindKeyframes || Recording.StartPending || Self->Replay.Rewinding ||
        !Recording.UnrepeatedChanges.IsEmpty()) {
        return;
    }
    const f64 LastSec = Recording.Keyframes.empty() ? 0.0 : Recording.Keyframes.back()->SimTimeSec;
    if (Recording.SimTimeSec < LastSec + Recording.KeyframeEverySec) {
        return;
    }
    bool SequenceRunning = false;
    std::as_const(Self->ActiveWorld)
        .Each<world::SequencePlayerRuntimeComponent>([&](world::EntityId,
                                                         const world::SequencePlayerRuntimeComponent& Run) {
            SequenceRunning = SequenceRunning || Run.IsRunning();
        });
    for (const auto& [Entity, Player] : Self->Sequences.GetPlayers()) {
        SequenceRunning = SequenceRunning || Player.ViewCamera.IsValid();
    }
    if (SequenceRunning) {
        return;
    }
    core::Result<navigation::NavigationSnapshot> Navigation = Self->Navigation.CaptureSnapshot();
    if (!Navigation) {
        return;
    }
    core::Result<physics::PhysicsSnapshot> Physics = Self->Physics.CaptureSnapshot();
    if (!Physics) {
        return;
    }
    core::Result<world::World::Snapshot> World = Self->ActiveWorld.CaptureSnapshot();
    if (!World) {
        return;
    }
    const auto* const Particles = std::as_const(Self->ActiveWorld).TryGetResource<particles::ParticleInstances>();
    const f64 ParticleLifetimeSec = Particles != nullptr ? static_cast<f64>(Particles->GetLongestLifetimeSec()) : 0.0;
    Recording.Keyframes.push_back(
        std::make_shared<const Impl::Keyframe>(Impl::Keyframe{
            .Tick = Recording.Ticks.GetTickCount(),
            .SimTimeSec = Recording.SimTimeSec,
            .SimTicksExecuted = Self->Stats.SimTicksExecuted,
            .RepeatedChanges = Recording.RepeatedChanges.Size(),
            .World = *std::move(World),
            .Physics = *std::move(Physics),
            .Animation = Self->Animation.CaptureSnapshot(),
            .Navigation = *std::move(Navigation),
            .SoundDraws = Self->Sounds.GetDrawCount(),
            .UiScreens = Self->Ui != nullptr ? Self->Ui->GetOpenScreens() : std::vector<std::string>{},
            .UiScreenChanges = Self->UiScreenChanges,
            .ParticlesGoneAtSec = Recording.SimTimeSec + ParticleLifetimeSec,
        })
    );
    if (Recording.Keyframes.size() > MaxKeyframes) {
        Impl::KeyframeList Kept;
        for (usize Index = 1; Index < Recording.Keyframes.size(); Index += 2) {
            Kept.push_back(std::move(Recording.Keyframes[Index]));
        }
        Recording.Keyframes = std::move(Kept);
        Recording.KeyframeEverySec *= 2.0;
    }
}

core::Result<void> Runtime::RestoreKeyframe(usize Index) {
    const Impl::Keyframe& Saved = *Self->Rewind.Keyframes[Index];
    if (core::Result<void> Restored = Self->ActiveWorld.RestoreSnapshot(Saved.World); !Restored) {
        return Restored;
    }
    if (core::Result<void> Restored = Self->Physics.RestoreSnapshot(Saved.Physics); !Restored) {
        return Restored;
    }
    Self->Animation.RestoreSnapshot(Saved.Animation);
    Self->Navigation.RestoreSnapshot(Saved.Navigation);
    Self->Sounds.ReleaseScene(Self->Audio);
    Self->Sounds.GetDrawCount() = Saved.SoundDraws;
    Self->Sequences.Release(Self->Audio);
    if (Self->Ui != nullptr && Self->Ui->GetOpenScreens() != Saved.UiScreens) {
        Self->Ui->ClearScreens();
        for (const std::string& Path : Saved.UiScreens) {
            core::Result<core::Json> Screen = ReadUiScreenFile(Path);
            if (core::Result<void> Opened =
                    Screen ? Self->Ui->OpenScreen(Path, *Screen) : core::Fail(std::move(Screen).error());
                !Opened) {
                return Opened;
            }
        }
    }
    Self->UiScreenChanges = Saved.UiScreenChanges;
    Self->Extractor.MotionHistory.Clear();
    Self->Latch.Reset();
    Self->Stepper.Reset();
    Self->Pacer.Reset();
    Self->Stats.SimTicksExecuted = Saved.SimTicksExecuted;
    if (auto* const Particles = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        Self->Particles.DropDrawnParticles(*Particles);
    }
    // The keyframe was taken before its tick's FrameUpdate stage ran.
    const world::FixedTime& SavedTick = *std::as_const(Self->ActiveWorld).TryGetResource<world::FixedTime>();
    if (!RunUndrawnFrameUpdate(Self->Stats.FramesExecuted, static_cast<f64>(SavedTick.DeltaSec))) {
        return core::Fail(core::ErrorCode::Internal, "the FrameUpdate stage did not run");
    }
    return {};
}

core::Result<core::Json> Runtime::RewindFromKeyframe(f64 TargetSec) {
    Impl::RewindState& Rewind = Self->Rewind;
    const u64 EndTick = Rewind.Ticks.CountTicksForSimTime(TargetSec);
    usize Found = Rewind.Keyframes.size();
    const f64 EndSec = Rewind.Ticks.GetSimTimeSec(EndTick);
    for (usize Index = 0; Index < Rewind.Keyframes.size() && Rewind.Keyframes[Index]->Tick <= EndTick; ++Index) {
        if (Rewind.Keyframes[Index]->ParticlesGoneAtSec <= EndSec) {
            Found = Index;
        }
    }
    if (Found == Rewind.Keyframes.size()) {
        return core::Fail(core::ErrorCode::NotFound, "no keyframe before that time");
    }
    if (core::Result<void> Restored = RestoreKeyframe(Found); !Restored) {
        PLANA_LOG_WARN("Rewind replays from the scene start: a keyframe did not restore: {}", Restored.error().Message);
        return core::Fail(std::move(Restored).error());
    }
    const Impl::Keyframe& From = *Rewind.Keyframes[Found];
    const core::Json& Timeline = Rewind.Timeline;
    const core::Json& RepeatedChanges = Timeline["repeated_changes"];

    Impl::InputRecordingState& Recording = Self->Recording;
    Recording.StartPending = false;
    Recording.StartTick = Timeline["start_tick"].AsU64().value_or(0);
    Recording.ScenePath = Timeline.StringOr("scene_path");
    Recording.StartScene = Timeline["start_scene"];
    Recording.StartInstanceEdits = Timeline["start_instance_edits"];
    Recording.StartGameState = core::StringId::FromText(Timeline.StringOr("start_game_state"));
    Recording.Tuning = Timeline["tuning"];
    Recording.WorldSeed = Timeline["world_seed"].AsU64().value_or(0);
    Recording.SceneEditRecordCount = Self->SceneEdits.GetRecordCount();
    Recording.HotReloadEvents = Self->Stats.HotReloadEventsApplied;
    Recording.UnrepeatedChanges = core::Json::MakeArray();
    Recording.RepeatedChanges = core::Json::MakeArray();
    for (usize Index = 0; Index < From.RepeatedChanges; ++Index) {
        Recording.RepeatedChanges.PushBack(RepeatedChanges[Index]);
    }
    Recording.Ticks = Rewind.Ticks;
    Recording.Ticks.KeepFirst(From.Tick);
    Recording.SimTimeSec = From.SimTimeSec;
    Recording.Keyframes.assign(
        Rewind.Keyframes.begin(),
        Rewind.Keyframes.begin() + static_cast<std::ptrdiff_t>(Found + 1)
    );
    Recording.KeyframeEverySec = Rewind.KeyframeEverySec;

    Self->SimulationPaused = false;
    Self->PendingSimulationSteps = 0;
    Impl::ReplayState& Replay = Self->Replay;
    Replay.Ticks = Rewind.Ticks;
    Replay.RepeatedChanges = RepeatedChanges;
    Replay.NextRepeatedChange = From.RepeatedChanges;
    Replay.Active = true;
    Replay.Rewinding = true;
    Replay.EndTick = EndTick;
    Replay.FastUntilTick = EndTick;
    Replay.Phase = "rewinding";
    Replay.NextTick = From.Tick;
    Replay.Source = Recording.ScenePath;
    Replay.ExpectedStateHash.clear();
    Replay.Result = core::Json::MakeObject();
    return core::Json{
        {"tick_count", EndTick - From.Tick},
        {"duration_sec", Rewind.Ticks.GetSimTimeSec(EndTick) - From.SimTimeSec},
        {"start_tick", Self->Stats.SimTicksExecuted},
        {"watch_from_tick", Self->Stats.SimTicksExecuted + (EndTick - From.Tick)},
        {"warnings", core::Json::MakeArray()},
        {"time_sec", Rewind.Ticks.GetSimTimeSec(EndTick)},
        {"from_keyframe_sec", From.SimTimeSec},
    };
}

}  // namespace plana::runtime
