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

void Runtime::Impl::CaptureKeyframeIfDue() {
    // A keyframe after an unrepeated change would hold what replaying from the scene start can't reproduce.
    if (Config.InputRecording != InputRecordingMode::InputAndKeyframes || Recording.StartPending ||
        Replay.Phase == ReplayPhase::Rewinding || !Recording.Recorded.UnrepeatedChanges.empty()) {
        return;
    }
    const f64 LastSec = Recording.Keyframes.empty() ? 0.0 : Recording.Keyframes.back()->SimTimeSec;
    if (Recording.SimTimeSec < LastSec + Recording.KeyframeEverySec) {
        return;
    }
    bool SequenceRunning = Sequences.HoldsViewCamera();
    std::as_const(ActiveWorld)
        .Each<world::SequencePlayerRuntimeComponent>([&](world::EntityId,
                                                         const world::SequencePlayerRuntimeComponent& Run) {
            SequenceRunning = SequenceRunning || Run.IsRunning();
        });
    if (SequenceRunning) {
        return;
    }
    core::Result<navigation::NavigationSnapshot> NavigationState = Navigation.CaptureSnapshot();
    if (!NavigationState) {
        return;
    }
    core::Result<physics::PhysicsSnapshot> PhysicsState = Physics.CaptureSnapshot();
    if (!PhysicsState) {
        return;
    }
    core::Result<world::World::Snapshot> World = ActiveWorld.CaptureSnapshot();
    if (!World) {
        return;
    }
    const auto* const Effects = std::as_const(ActiveWorld).TryGetResource<particles::ParticleInstances>();
    const f64 ParticleLifetimeSec = Effects != nullptr ? static_cast<f64>(Effects->GetLongestLifetimeSec()) : 0.0;
    Recording.Keyframes.push_back(
        std::make_shared<const Keyframe>(Keyframe{
            .Tick = Recording.Recorded.Ticks.GetTickCount(),
            .SimTimeSec = Recording.SimTimeSec,
            .SimTicksExecuted = Stats.SimTicksExecuted,
            .LocalPlayers = LocalPlayers,
            .RepeatedChanges = Recording.Recorded.RepeatedChanges.size(),
            .World = *std::move(World),
            .Physics = *std::move(PhysicsState),
            .Animation = Animation.CaptureSnapshot(),
            .Navigation = *std::move(NavigationState),
            .SoundDraws = Sounds.GetDrawCount(),
            .UiScreens = Ui != nullptr ? Ui->GetOpenScreens() : std::vector<std::string>{},
            .UiScreenChanges = UiScreenChanges,
            .ParticlesGoneAtSec = Recording.SimTimeSec + ParticleLifetimeSec,
        })
    );
    if (Recording.Keyframes.size() > MaxKeyframes) {
        KeyframeList Kept;
        for (usize Index = 1; Index < Recording.Keyframes.size(); Index += 2) {
            Kept.push_back(std::move(Recording.Keyframes[Index]));
        }
        Recording.Keyframes = std::move(Kept);
        Recording.KeyframeEverySec *= 2.0;
    }
}

core::Result<void> Runtime::Impl::RestoreKeyframe(usize Index) {
    const Keyframe& Saved = *Rewind.Keyframes[Index];
    if (core::Result<void> Restored = ActiveWorld.RestoreSnapshot(Saved.World); !Restored) {
        return Restored;
    }
    if (core::Result<void> Restored = Physics.RestoreSnapshot(Saved.Physics); !Restored) {
        return Restored;
    }
    Animation.RestoreSnapshot(Saved.Animation);
    Navigation.RestoreSnapshot(Saved.Navigation);
    Sounds.ReleaseScene(Audio);
    Sounds.SetDrawCount(Saved.SoundDraws);
    Sequences.Release(Audio);
    if (core::Result<void> Restored = RestoreUiScreens(Saved.UiScreens); !Restored) {
        return Restored;
    }
    UiScreenChanges = Saved.UiScreenChanges;
    Extractor.MotionHistory.Clear();
    Latch.Reset();
    Stepper.Reset();
    Pacer.Reset();
    Stats.SimTicksExecuted = Saved.SimTicksExecuted;
    SetLocalPlayers(Saved.LocalPlayers);
    if (auto* const Effects = ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        Particles.DropDrawnParticles(*Effects);
    }
    // The keyframe was taken before its tick's FrameUpdate stage ran.
    const world::FixedTime& SavedTick = *std::as_const(ActiveWorld).TryGetResource<world::FixedTime>();
    if (!RunUndrawnFrameUpdate(Stats.FramesExecuted, static_cast<f64>(SavedTick.DeltaSec))) {
        return core::Fail(core::ErrorCode::Internal, "the FrameUpdate stage did not run");
    }
    return {};
}

std::optional<usize> Runtime::Impl::RestoreKeyframeBefore(u64 EndTick) {
    const f64 EndSec = Rewind.Recorded->Ticks.GetSimTimeSec(EndTick);
    std::optional<usize> Found;
    for (usize Index = 0; Index < Rewind.Keyframes.size() && Rewind.Keyframes[Index]->Tick <= EndTick; ++Index) {
        if (Rewind.Keyframes[Index]->ParticlesGoneAtSec <= EndSec) {
            Found = Index;
        }
    }
    if (!Found.has_value()) {
        return std::nullopt;
    }
    if (const core::Result<void> Restored = RestoreKeyframe(*Found); !Restored) {
        PLANA_LOG_WARN("Rewind replays from the scene start: a keyframe did not restore: {}", Restored.error().Message);
        return std::nullopt;
    }
    const Keyframe& From = *Rewind.Keyframes[*Found];
    PlayRecording UntilKeyframe = *Rewind.Recorded;
    UntilKeyframe.Ticks.KeepFirst(From.Tick);
    UntilKeyframe.OtherPlayerTicks.KeepFirst(From.Tick);
    UntilKeyframe.RepeatedChanges.resize(From.RepeatedChanges);
    UntilKeyframe.UnrepeatedChanges.clear();
    Recording = InputRecordingState{
        .StartPending = false,
        .Recorded = std::move(UntilKeyframe),
        .SceneEditRecordCount = SceneEdits.GetRecordCount(),
        .HotReloadEvents = Stats.HotReloadEventsApplied,
        .SimTimeSec = From.SimTimeSec,
        .Keyframes = Rewind.Keyframes,
        .KeyframeEverySec = Rewind.KeyframeEverySec,
    };
    Recording.Keyframes.resize(*Found + 1);
    return Found;
}

}  // namespace plana::runtime
