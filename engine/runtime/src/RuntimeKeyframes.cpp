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
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"

namespace plana::runtime {

namespace {

// Past this many keyframes every other one is dropped and the spacing doubles, so a long play keeps a bounded count.
constexpr usize MaxKeyframes = 32;

}  // namespace

void Runtime::CaptureKeyframeIfDue() {
    Impl::InputRecordingState& Recording = Self->Recording;
    // A keyframe after an unrepeated change would hold what replaying from the scene start can't reproduce.
    if (Self->Config.InputRecording != InputRecordingMode::InputAndKeyframes || Recording.StartPending ||
        Self->Replay.Phase == ReplayPhase::Rewinding || !Recording.Recorded.UnrepeatedChanges.empty()) {
        return;
    }
    const f64 LastSec = Recording.Keyframes.empty() ? 0.0 : Recording.Keyframes.back()->SimTimeSec;
    if (Recording.SimTimeSec < LastSec + Recording.KeyframeEverySec) {
        return;
    }
    bool SequenceRunning = false;
    std::as_const(Self->ActiveWorld)
        .Each<world::CameraRuntimeComponent>([&](world::EntityId, const world::CameraRuntimeComponent& Camera) {
            SequenceRunning = SequenceRunning || Camera.ShownBySequence;
        });
    std::as_const(Self->ActiveWorld)
        .Each<world::SequencePlayerRuntimeComponent>([&](world::EntityId,
                                                         const world::SequencePlayerRuntimeComponent& Run) {
            SequenceRunning = SequenceRunning || Run.IsRunning();
        });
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
            .Tick = Recording.Recorded.Ticks.GetTickCount(),
            .SimTimeSec = Recording.SimTimeSec,
            .SimTicksExecuted = Self->Stats.SimTicksExecuted,
            .LocalPlayers = Self->LocalPlayers,
            .RepeatedChanges = Recording.Recorded.RepeatedChanges.size(),
            .World = *std::move(World),
            .Physics = *std::move(Physics),
            .Animation = Self->Animation.CaptureSnapshot(),
            .Navigation = *std::move(Navigation),
            .SoundDraws = Self->Sounds.GetDrawCount(),
            .UiScreens = Self->Ui->GetOpenScreens(),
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
    Self->Sounds.SetDrawCount(Saved.SoundDraws);
    Self->Sequences.Release(Self->Audio);
    if (core::Result<void> Restored = RestoreUiScreens(Saved.UiScreens); !Restored) {
        return Restored;
    }
    Self->UiScreenChanges = Saved.UiScreenChanges;
    Self->Extractor.MotionHistory.Clear();
    Self->Latch.Reset();
    Self->Stepper.Reset();
    Self->Pacer.Reset();
    Self->Stats.SimTicksExecuted = Saved.SimTicksExecuted;
    SetLocalPlayers(Saved.LocalPlayers);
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

std::optional<usize> Runtime::RestoreKeyframeBefore(u64 EndTick) {
    const Impl::RewindState& Rewind = Self->Rewind;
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
    const Impl::Keyframe& From = *Rewind.Keyframes[*Found];
    PlayRecording UntilKeyframe = *Rewind.Recorded;
    UntilKeyframe.Ticks.KeepFirst(From.Tick);
    UntilKeyframe.OtherPlayerTicks.KeepFirst(From.Tick);
    UntilKeyframe.RepeatedChanges.resize(From.RepeatedChanges);
    UntilKeyframe.UnrepeatedChanges.clear();
    Self->Recording = Impl::InputRecordingState{
        .StartPending = false,
        .Recorded = std::move(UntilKeyframe),
        .SceneEditRecordCount = Self->SceneEdits.GetRecordCount(),
        .HotReloadEvents = Self->Stats.HotReloadEventsApplied,
        .SimTimeSec = From.SimTimeSec,
        .Keyframes = Rewind.Keyframes,
        .KeyframeEverySec = Rewind.KeyframeEverySec,
    };
    Self->Recording.Keyframes.resize(*Found + 1);
    return Found;
}

}  // namespace plana::runtime
